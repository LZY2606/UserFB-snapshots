/*
 * decaffeinate suggestions:
 * DS101: Remove unnecessary use of Array.from
 * DS102: Remove unnecessary code created because of implicit returns
 * DS103: Rewrite code to no longer use __guard__, or convert again using --optional-chaining
 * DS104: Avoid inline assignments
 * DS205: Consider reworking code to avoid use of IIFEs
 * DS207: Consider shorter variations of null checks
 * Full docs: https://github.com/decaffeinate/decaffeinate/blob/master/docs/suggestions.md
 */

import * as Graph from "../graph";
import { Program, Layout } from "../linker";
import { resolveCallback, describeShape } from "../glsl/signature";

const debug = false;

export class Block {
  static previous(outlet) {
    return outlet.input != null ? outlet.input.node.owner : undefined;
  }

  constructor(delay) {
    // Subclasses can pass `delay` to allow them to initialize before they call
    // `@construct`.
    if (delay == null) {
      delay = false;
    }
    if (!delay) {
      this.construct();
    }
  }

  construct() {
    let left;
    if (this.namespace == null) {
      this.namespace = Program.entry();
    }
    return (this.node = new Graph.Node(
      this,
      (left =
        typeof this.makeOutlets === "function"
          ? this.makeOutlets()
          : undefined) != null
        ? left
        : {}
    ));
  }

  refresh() {
    let left;
    return this.node.setOutlets(
      (left =
        typeof this.makeOutlets === "function"
          ? this.makeOutlets()
          : undefined) != null
        ? left
        : {}
    );
  }

  clone() {
    return new Block();
  }

  // Compile a new program starting from this block
  compile(language, namespace) {
    const program = new Program(
      language,
      namespace != null ? namespace : Program.entry(),
      this.node.graph
    );
    this.call(program, 0);
    return program.assemble();
  }

  // Link up programs into a layout, starting from this block
  link(language, namespace) {
    const module = this.compile(language, namespace);

    const layout = new Layout(language, this.node.graph);
    this._include(module, layout, 0);
    this.export(layout, 0);
    return layout.link(module);
  }

  // Subclassed methods
  call(_program, _depth) {}
  callback(_layout, _depth, _name, _external, _outlet) {}
  export(_layout, _depth) {}

  // Info string for debugging
  _info(suffix) {
    let string =
      (this.node.owner.snippet != null
        ? this.node.owner.snippet._name
        : undefined) != null
        ? this.node.owner.snippet != null
          ? this.node.owner.snippet._name
          : undefined
        : this.node.owner.namespace;
    if (suffix != null) {
      return (string += "." + suffix);
    }
  }

  // Create an outlet for a signature definition
  _outlet(def, props) {
    const outlet = Graph.Outlet.make(def, props);
    outlet.meta.def = def;
    return outlet;
  }

  // Make a call to this module in the given program
  _call(module, program, depth) {
    return program.call(this.node, module, depth);
  }

  // Require this module's dependencies in the given program
  _require(module, program) {
    return program.require(this.node, module);
  }

  // Make a call to all connected inputs
  _inputs(module, program, depth) {
    return (() => {
      const result = [];
      for (const arg of Array.from(module.main.signature)) {
        const outlet = this.node.get(arg.name);
        result.push(
          __guard__(Block.previous(outlet), (x) => x.call(program, depth + 1))
        );
      }
      return result;
    })();
  }

  // Insert callback to this module in the given layout
  _callback(module, layout, depth, name, external, outlet) {
    return layout.callback(this.node, module, depth, name, external, outlet);
  }

  // Include this module in the given layout
  _include(module, layout, depth) {
    return layout.include(this.node, module, depth);
  }

  // Link this module's connected callbacks
  _link(module, layout, depth) {
    debug && console.log("block::_link", this.toString(), module.namespace);
    return (() => {
      const result = [];
      for (const key of Array.from(module.symbols)) {
        const ext = module.externals[key];
        const port = ext.port || ext.name;
        let outlet = this.node.get(port);
        if (!outlet) {
          throw new OutletError(
            `External not found on ${this._info(port)}`
          );
        }

        if (outlet.meta.child != null) {
          continue;
        }

        let parent = outlet;

        // eslint-disable-next-line prefer-const
        let block;
        while (!block && parent) {
          [parent, outlet] = Array.from([outlet.meta.parent, parent]);
        }

        block = Block.previous(outlet);
        if (!block) {
          // Overloaded callbacks get a concrete signature error (missing vs.
          // ambiguous) instead of the generic missing-connection message.
          if (ext.overloaded) {
            this._resolveOverload(ext, outlet);
          }
          throw new OutletError(
            `Missing connection on ${this._info(port)}`
          );
        }

        // For overloaded callbacks, validate the connected provider against
        // the full declaration shape and detect non-unique candidate pools.
        if (ext.overloaded) {
          this._resolveOverload(ext, outlet);
        }

        debug && console.log("callback -> ", this.toString(), port, outlet);
        block.callback(layout, depth + 1, key, ext, outlet.input);
        result.push(
          block != null ? block.export(layout, depth + 1) : undefined
        );
      }
      return result;
    })();
  }

  // Collect every callback implementation offered in this graph scope (and
  // enclosing parent graphs), along with its full shape, for shape-based
  // (order independent) resolution when no provider is wired up.
  _callbackCandidates() {
    const candidates = [];
    let graph = this.node.graph;
    while (graph) {
      for (const node of Array.from(graph.nodes)) {
        for (const outlet of Array.from(node.outputs)) {
          const shape =
            outlet.meta && (outlet.meta.implShape || outlet.meta.shape);
          if (!shape) continue;
          const owner = node.owner;
          candidates.push({
            name: shape.name,
            fragment: owner.snippet ? owner.snippet._name : owner.namespace,
            shape,
            outlet,
          });
        }
      }
      graph = graph.parent;
    }
    return candidates;
  }

  // Resolve an overloaded declaration against the graph's providers. Throws a
  // concrete signature error for missing / mismatched / ambiguous candidates.
  // A successfully wired provider is the unique, explicit choice; the candidate
  // pool is only consulted when no provider is connected, which is precisely
  // where "no candidate" versus "ambiguous candidates" has to be decided.
  _resolveOverload(ext, declarationOutlet) {
    const provider = declarationOutlet.input;
    const where = ext.fragment ? ` in snippet \`${ext.fragment}\`` : "";

    if (!provider) {
      // resolveCallback throws a concrete no-match / ambiguity signature error.
      resolveCallback(ext, this._callbackCandidates());
      return;
    }

    const providerShape =
      provider.meta && (provider.meta.implShape || provider.meta.shape);
    if (!providerShape || providerShape.match !== ext.shape.match) {
      const wanted = ext.shape.proto || describeShape(ext.shape, ext.name);
      const got = providerShape
        ? describeShape(providerShape, providerShape.name)
        : "(untyped provider)";
      throw new OutletError(
        `Shape mismatch linking overloaded callback${where}: expected ${wanted}, ` +
          `but the connected provider is ${got}.`
      );
    }
  }

  // Trace backwards to discover callbacks further up
  _trace(module, layout, depth) {
    debug && console.log("block::_trace", this.toString(), module.namespace);
    return (() => {
      const result = [];
      for (const arg of Array.from(module.main.signature)) {
        const outlet = this.node.get(arg.name);
        result.push(
          __guard__(Block.previous(outlet), (x) => x.export(layout, depth + 1))
        );
      }
      return result;
    })();
  }
}

const OutletError = function (message) {
  const e = new Error(message);
  e.name = "OutletError";
  return e;
};

OutletError.prototype = new Error();

function __guard__(value, transform) {
  return typeof value !== "undefined" && value !== null
    ? transform(value)
    : undefined;
}
