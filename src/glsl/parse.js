/*
 * decaffeinate suggestions:
 * DS101: Remove unnecessary use of Array.from
 * DS102: Remove unnecessary code created because of implicit returns
 * DS201: Simplify complex destructure assignments
 * DS205: Consider reworking code to avoid use of IIFEs
 * DS207: Consider shorter variations of null checks
 * Full docs: https://github.com/decaffeinate/decaffeinate/blob/master/docs/suggestions.md
 */
import tokenize from "glsl-tokenizer/string";
import parser from "@sicmutils/glsl-parser/direct";
import { decl } from "./decl";
import { SHADOW_ARG, RETURN_ARG } from "./constants";
import {
  SUPPORTED_SPECS,
  conflictMessage,
  dirShapeOf,
  identityOf,
  shapeOf,
  signatureText,
  typeShapeOf,
} from "./signature";

let debug = false;

/*
parse GLSL into AST
extract all global symbols and make type signatures
*/
// Parse a GLSL snippet
export const parse = function (name, code) {
  const ast = parseGLSL(name, code);
  return processAST(ast, code, name);
};

// Parse GLSL language into AST
const parseGLSL = function (name, code) {
  let ast, tock;
  let errors = [];
  if (debug) {
    tock = tick();
  }

  try {
    const tokens = tokenize(code);
    ast = parser(tokens);
  } catch (e) {
    errors = [{ message: e }];
  }

  if (debug) {
    tock("GLSL Tokenize & Parse");
  }

  const fmt = function (code) {
    code = code.split("\n");
    const max = ("" + code.length).length;
    const pad = function (v) {
      if ((v = "" + v).length < max) {
        return ("       " + v).slice(-max);
      } else {
        return v;
      }
    };
    return code.map((line, i) => `${pad(i + 1)}: ${line}`).join("\n");
  };

  if (!ast || errors.length) {
    if (!name) {
      name = "(inline code)";
    }
    console.warn(fmt(code));
    for (const error of errors) {
      console.error(`${name} -`, error.message);
    }
    throw new Error("GLSL parse error");
  }

  return ast;
};

// Process AST for compilation
const processAST = function (ast, code, name) {
  let tock;
  if (debug) {
    tock = tick();
  }

  // Walk AST tree and collect global declarations
  const symbols = [];
  walk(mapSymbols, collect(symbols), ast, "");

  // Sort symbols into bins
  const [main, internals, externals] = Array.from(
    sortSymbols(symbols, name || "(inline code)")
  );

  // Extract storage/type signatures of symbols
  const signatures = extractSignatures(
    main,
    internals,
    externals,
    name || "(inline code)",
    overloadedNames(symbols)
  );

  if (debug) {
    tock("GLSL AST");
  }

  return { ast, code, signatures };
};

// Extract functions and external symbols from AST
const mapSymbols = function (node, collect) {
  switch (node.type) {
    case "decl":
      collect(decl.node(node));
      return false;
  }
  return true;
};

const collect = (out) =>
  function (value) {
    if (value != null) {
      Array.from(value).map((obj) => out.push(obj));
    }
  };

// Identify internals, externals and main function.
// Function symbols are keyed by full identity (name + ordered param shapes),
// so every overload of the same name survives independently.
const sortSymbols = function (symbols, parseName) {
  let main = null;
  const internals = [];
  const externals = [];

  // identity key -> { external: symbol|undefined, definition: symbol|undefined }
  const functions = {};
  const maybe = {};
  let found = false;

  const register = function (symbol) {
    if (symbol.decl !== "function") {
      return null;
    }
    const key = identityOf(symbol);
    let entry = functions[key];
    if (!entry) {
      entry = functions[key] = {
        external: null,
        definition: null,
      };
    }
    return entry;
  };

  for (const s of Array.from(symbols)) {
    if (s.decl === "function") {
      const entry = register(s);

      if (!s.body) {
        // Forward declaration / external callback of this overload.
        if (entry.external) {
          // Repeated prototype of the same identity: validate and merge.
          if (!compatible(entry.external, s)) {
            throw new ParseError(conflictMessage(parseName, entry.external, s));
          }
        } else {
          entry.external = s;
          externals.push(s);
          maybe[identityOf(s)] = true;
        }
      } else {
        if (entry.definition) {
          // Two bodies with the same identity would redefine the function.
          throw new ParseError(
            `Duplicate function definition in fragment \`${parseName}\`: ` +
              signatureText(s)
          );
        }
        if (entry.external && !compatible(entry.external, s)) {
          throw new ParseError(conflictMessage(parseName, entry.external, s));
        }

        // Remove the matching external prototype only; other overloads stay.
        const key = identityOf(s);
        if (maybe[key]) {
          const idx = externals.indexOf(entry.external);
          if (idx >= 0) {
            externals.splice(idx, 1);
          }
          delete maybe[key];
          entry.external = null;
        }
        entry.definition = s;
        internals.push(s);

        // Last function is main unless there is a function called 'main'.
        if (s.ident === "main") {
          main = s;
          found = true;
        } else if (!found) {
          main = s;
        }
      }
      continue;
    }

    if (!s.body) {
      // Unmarked globals are definitely internal
      if (s.storage === "global") {
        internals.push(s);

        // Possible external
      } else {
        externals.push(s);
        maybe[s.ident] = true;
      }
    } else {
      // Remove earlier forward declaration (non-function globals)
      if (maybe[s.ident]) {
        for (let i = externals.length - 1; i >= 0; i--) {
          if (externals[i].ident === s.ident) {
            externals.splice(i, 1);
          }
        }
        delete maybe[s.ident];
      }

      // Internal function
      internals.push(s);

      // Last function is main
      // unless there is a function called 'main'
      if (s.ident === "main") {
        main = s;
        found = true;
      } else if (!found) {
        main = s;
      }
    }
  }

  return [main, internals, externals];
};

// Same identity implies identical ordered parameter types; the return spec
// and the in/out/inout directions still have to agree for the declarations
// to be the same overload. Parameter names are irrelevant.
const compatible = function (a, b) {
  if (a.type !== b.type || a.args.length !== b.args.length) {
    return false;
  }
  return dirShapeOf(a.args) === dirShapeOf(b.args);
};

const ParseError = function (message) {
  const e = new Error(message);
  e.name = "ParseError";
  return e;
};

// Names that name more than one distinct function identity in the fragment.
// A lone callback (even one with repeated identical prototypes) is not an
// overload group and keeps the legacy single-callback linkage behavior.
const overloadedNames = function (symbols) {
  const identities = {};
  for (const s of Array.from(symbols)) {
    if (s.decl !== "function") {
      continue;
    }
    const set = (identities[s.ident] = identities[s.ident] || {});
    set[identityOf(s)] = true;
  }
  const names = {};
  for (const name in identities) {
    if (Object.keys(identities[name]).length > 1) {
      names[name] = true;
    }
  }
  return names;
};

// Generate type signatures and appropriate ins/outs
const extractSignatures = function (
  main,
  internals,
  externals,
  parseName,
  overloads
) {
  let symbol;
  const sigs = {
    uniform: [],
    attribute: [],
    varying: [],
    external: [],
    internal: [],
    global: [],
    main: null,
  };

  const defn = (symbol) =>
    decl.type(
      symbol.ident,
      symbol.type,
      symbol.quant,
      symbol.count,
      symbol.inout,
      symbol.storage
    );

  const validateSpecs = function (symbol) {
    // `void` is only legal as the return type; sampler types keep working for
    // legacy snippets even though sampler overloads are not part of this work.
    const returnSpecs = SUPPORTED_SPECS.concat(["void", "sampler2D", "samplerCube"]);
    const argSpecs = SUPPORTED_SPECS.concat(["sampler2D", "samplerCube"]);

    if (!returnSpecs.includes(symbol.type)) {
      throw new ParseError(
        `Unsupported return type \`${symbol.type}\` in fragment ` +
          `\`${parseName}\`: ${signatureText(symbol)}`
      );
    }
    for (const arg of symbol.args) {
      if (!argSpecs.includes(arg.type)) {
        throw new ParseError(
          `Unsupported type \`${arg.type}\` in fragment \`${parseName}\`: ` +
            signatureText(symbol)
        );
      }
      if (arg.quant) {
        const n = Number(arg.count);
        if (!Number.isInteger(n) || n <= 0) {
          throw new ParseError(
            `Array length must be a positive integer constant in fragment ` +
              `\`${parseName}\`: ${signatureText(symbol)}`
          );
        }
      }
    }
  };

  const func = function (symbol, inout) {
    let d;
    validateSpecs(symbol);
    const isOverload = !!overloads[symbol.ident];
    const shape = shapeOf(symbol.args);
    const typeShape = typeShapeOf(symbol.args);
    const dirShape = dirShapeOf(symbol.args);
    const signature = Array.from(symbol.args).map((arg) => defn(arg));

    // Split inouts into in and out
    for (d of Array.from(signature)) {
      if (d.inout === decl.inout) {
        const a = d;
        const b = d.copy();

        a.inout = decl.in;
        b.inout = decl.out;
        b.meta = { shadow: a.name };
        b.name += SHADOW_ARG;
        a.meta = { shadowed: b.name };

        signature.push(b);
      }
    }

    // Add output for return type
    if (symbol.type !== "void") {
      signature.unshift(decl.type(RETURN_ARG, symbol.type, false, "", "out"));
    }

    // Only genuine overload groups carry shape metadata; a lone callback
    // keeps plain name-based ports and the legacy linkage behavior.
    if (isOverload) {
      for (d of Array.from(signature)) {
        d.overloadShape = shape;
      }
    }

    // Make type string
    const inTypes = (() => {
      const result = [];
      for (d of Array.from(signature)) {
        if (d.inout === decl.in) {
          result.push(d.type);
        }
      }
      return result;
    })().join(",");
    const outTypes = (() => {
      const result1 = [];
      for (d of Array.from(signature)) {
        if (d.inout === decl.out) {
          result1.push(d.type);
        }
      }
      return result1;
    })().join(",");
    const type = `(${inTypes})(${outTypes})`;

    const result = {
      name: symbol.ident,
      type,
      signature,
      inout,
      spec: symbol.type,
      // True only when the fragment declares multiple identities with this
      // name; legacy single callbacks leave this false and stay name-based.
      overloaded: isOverload,
      retSpec: symbol.type,
      argCount: symbol.args.length,
    };

    if (isOverload) {
      // Overload bookkeeping: identity is name + ordered parameter types.
      result.ident = symbol.ident;
      result.typeShape = typeShape; // ordered parameter types (identity)
      result.dirShape = dirShape; // ordered parameter directions
      result.shape = shape; // full shape (types + directions) for matching
    }

    return result;
  };

  // Main
  sigs.main = func(main, decl.out);

  // Internals (for name replacement only); full overload shapes are kept so
  // the string compiler can rewrite every declared form independently.
  for (symbol of Array.from(internals)) {
    if (symbol.decl === "function") {
      sigs.internal.push(func(symbol, decl.in));
    } else {
      sigs.internal.push({
        name: symbol.ident,
      });
    }
  }

  // Externals
  for (symbol of Array.from(externals)) {
    let def;
    switch (symbol.decl) {
      // Uniforms/attributes/varyings
      case "external":
        def = defn(symbol);
        sigs[symbol.storage].push(def);
        break;

      // Callbacks (each overload is a separate external signature)
      case "function":
        def = func(symbol, decl.in);
        sigs.external.push(def);
        break;
    }
  }

  return sigs;
};

// Walk AST, apply map and collect values
debug = false;

export const walk = function (map, collect, node, indent) {
  debug &&
    console.log(
      indent,
      node.type,
      node.token != null ? node.token.data : undefined,
      node.token != null ? node.token.type : undefined
    );

  const recurse = map(node, collect);

  if (recurse) {
    for (let i = 0; i < node.children.length; i++) {
      const child = node.children[i];
      walk(map, collect, child, indent + "  ", debug);
    }
  }

  return null;
};

// #####

const tick = function () {
  const now = +new Date();
  return function (label) {
    const delta = +new Date() - now;
    console.log(label, delta + " ms");
    return delta;
  };
};
