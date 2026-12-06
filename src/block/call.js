/*
 * decaffeinate suggestions:
 * DS101: Remove unnecessary use of Array.from
 * DS102: Remove unnecessary code created because of implicit returns
 * Full docs: https://github.com/decaffeinate/decaffeinate/blob/master/docs/suggestions.md
 */
import { Block } from "./block";

export class Call extends Block {
  constructor(snippet) {
    super(true);

    this.snippet = snippet;
    this.namespace = snippet.namespace;
    this.construct();
  }

  clone() {
    return new Call(this.snippet);
  }

  makeOutlets() {
    const main = this.snippet.main.signature;
    const { externals } = this.snippet;
    const { symbols } = this.snippet;

    const params = Array.from(main).map((outlet) =>
      this._outlet(outlet, { callback: false })
    );
    // One outlet per callback shape. Overloaded declarations share a GLSL name
    // but get distinct ports so they never collide on the node. The original
    // signature object is kept in meta.def for code generation.
    const callbacks = Array.from(symbols).map((key) => {
      const def = externals[key];
      const port = def.port || def.name;
      const descriptor = {
        inout: def.inout,
        name: port,
        hint: port,
        type: def.type,
      };
      return this._outlet(descriptor, {
        callback: true,
        shape: def.shape,
        def,
        glslName: def.name,
        port,
      });
    });

    return params.concat(callbacks);
  }

  call(program, depth) {
    this._call(this.snippet, program, depth);
    return this._inputs(this.snippet, program, depth);
  }

  export(layout, depth) {
    if (!layout.visit(this.namespace, depth)) {
      return;
    }

    this._link(this.snippet, layout, depth);
    return this._trace(this.snippet, layout, depth);
  }
}
