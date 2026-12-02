/*
  Overloaded callback tests.

  Three groups:
    signatures - parsing, identity, merging and conflict handling
    linkage    - graph binding, isolate scoping, reuse and link-time matching
    compat     - legacy single-callback behavior and CPU execution

  Cases that execute generated GLSL go through the bounded GLSL->C++ bridge
  (task_support/glsl_cpu.mjs): every output component is checked isfinite then
  compared against an explicit expected value.
*/

import { load } from "../src/index.js";
import { parse } from "../src/glsl/parse.js";
import { execute } from "../task_support/glsl_cpu.mjs";

// ---- Shared fixtures -----------------------------------------------------

const SCALAR_VECTOR_MAIN =
  "float shade(float x);" +
  "vec3 shade(vec3 x);" +
  "void main(){" +
  "  float a = shade(2.0);" +
  "  vec3 b = shade(vec3(1.0,2.0,3.0));" +
  "  gl_FragColor = vec4(a, b);" +
  "}";

const scalarSnippet = "float scalar(float x){ return x * 2.0; }";
const vectorSnippet = "vec3 vector(vec3 x){ return x + vec3(1.0,2.0,3.0); }";

// Build a fresh library graph for the scalar/vector overload fixture.
function scalarVectorGraph(extra = {}) {
  const sg = load(
    Object.assign(
      { scalar: scalarSnippet, vector: vectorSnippet, main: SCALAR_VECTOR_MAIN },
      extra
    )
  );
  return sg
    .shader()
    .require("scalar")
    .require("vector")
    .pipe("main");
}

// Count how often a (regex) pattern appears in generated source.
function countMatches(source, re) {
  return (source.match(re) || []).length;
}

export const cases = [];

// ===========================================================================
// signatures
// ===========================================================================

cases.push({
  group: "signatures",
  name: "preserves each overload as an independent external signature",
  run(check) {
    const program = parse("overloaded", SCALAR_VECTOR_MAIN);
    const externals = program.signatures.external;
    check(externals.length === 2, "two external overload declarations kept");
    check(externals[0].name === "shade", "first keeps GLSL name");
    check(externals[1].name === "shade", "second keeps GLSL name");
    check(externals[0].shape === "float", "first shape is float");
    check(externals[1].shape === "vec3", "second shape is vec3");
    check(
      externals[0].type === "(f)(f)" && externals[1].type === "(v3)(v3)",
      "short type strings stay distinct"
    );
    check(
      externals.every((e) => e.overloaded === true),
      "both are marked as members of an overload group"
    );
  },
});

cases.push({
  group: "signatures",
  name: "builds graph nodes with same-named but distinct callback ports",
  run(check) {
    const graph = scalarVectorGraph().graph();
    const callNode = graph.nodes.find((n) => n.owner.constructor.name === "Call");
    check(!!callNode, "consumer call node exists");
    const callbackPorts = callNode.all.filter((o) => o.meta && o.meta.callback);
    check(callbackPorts.length === 2, "two callback ports created");
    check(
      callbackPorts.every((o) => o.name === "shade"),
      "both ports share the GLSL name"
    );
    const shapes = callbackPorts
      .map((o) => o.meta.def.shape)
      .sort()
      .join(",");
    check(shapes === "float,vec3", "ports carry distinct overload shapes");
  },
});

cases.push({
  group: "signatures",
  name: "merges repeated identical prototypes into one external",
  run(check) {
    const code =
      "float shade(float x);" +
      "float shade(in float y);" + // same identity, omitted dir == in
      "void main(){ gl_FragColor = vec4(shade(1.0)); }";
    const program = parse("dup", code);
    const externals = program.signatures.external;
    check(externals.length === 1, "duplicate prototype merges to one external");
    check(externals[0].name === "shade", "merged external keeps its name");
    check(
      externals[0].overloaded === false,
      "a lone repeated prototype is not an overload group"
    );
  },
});

cases.push({
  group: "signatures",
  name: "errors on return type conflict with full signature and fragment",
  run(check) {
    const code =
      "float shade(float x);" +
      "vec3 shade(float y);" + // same param types, different return type
      "void main(){ float a = shade(1.0); }";
    let threw = null;
    try {
      parse("badReturn", code);
    } catch (e) {
      threw = e;
    }
    check(threw !== null, "conflicting return type throws at parse");
    check(
      /badReturn/.test(threw && threw.message),
      "error names the fragment"
    );
    check(
      /float shade\(float x\)/.test(threw && threw.message) &&
        /vec3 shade\(float y\)/.test(threw && threw.message),
      "error includes both complete signatures"
    );
  },
});

cases.push({
  group: "signatures",
  name: "errors on parameter direction conflict instead of overloading",
  run(check) {
    const code =
      "float shade(float x);" +
      "float shade(out float y);" + // same param type, different direction
      "void main(){ shade(1.0); }";
    let threw = null;
    try {
      parse("badDir", code);
    } catch (e) {
      threw = e;
    }
    check(threw !== null, "direction conflict throws at parse");
    check(
      /badDir/.test(threw && threw.message),
      "error names the fragment"
    );
    check(
      /out float y/.test(threw && threw.message),
      "error shows the offending out parameter"
    );
  },
});

cases.push({
  group: "signatures",
  name: "treats array length as part of the function type",
  run(check) {
    const code =
      "float pick(float a[2]);" +
      "float pick(float b[3]);" +
      "void main(){ float x[2]; float y[3]; pick(x); pick(y); }";
    const program = parse("arrays", code);
    const externals = program.signatures.external;
    check(externals.length === 2, "array overloads stay separate");
    check(
      externals[0].typeShape === "float[2]" &&
        externals[1].typeShape === "float[3]",
      "ordered type shapes include array lengths"
    );
    check(
      externals[0].type === externals[1].type,
      "short fv type alone cannot distinguish them"
    );
    check(
      externals[0].shape !== externals[1].shape,
      "full declared shapes still differ"
    );
  },
});

cases.push({
  group: "signatures",
  name: "removes only the internally defined overload's external declaration",
  run(check) {
    const code =
      "float shade(float x);" + // external
      "vec3 shade(vec3 x){ return x + vec3(1.0); }" + // internal definition
      "void main(){ shade(1.0); shade(vec3(2.0)); }";
    const program = parse("partial", code);
    const externals = program.signatures.external;
    check(externals.length === 1, "only the external overload remains");
    check(externals[0].shape === "float", "the float overload stays external");
    const internalNames = program.signatures.internal
      .filter((s) => s.signature)
      .map((s) => s.ident);
    check(
      internalNames.filter((n) => n === "shade").length === 1,
      "the vec3 overload is internal"
    );
  },
});

cases.push({
  group: "signatures",
  name: "supports int float vec and mat parameter and return types",
  run(check) {
    const code =
      "int   pick(int x);" +
      "float pick(float x);" +
      "vec2  pick(vec2 x);" +
      "vec4  pick(mat4 x, vec4 y);" +
      "void main(){ float a = float(pick(1)) + pick(1.0);" +
      " vec2 b = pick(vec2(1.0)); vec4 c = pick(mat4(1.0), vec4(1.0));" +
      " gl_FragColor = vec4(a, b, c.x); }";
    const program = parse("types", code);
    const shapes = program.signatures.external.map((e) => e.typeShape);
    check(shapes.length === 4, "four distinct overloads parsed");
    check(shapes.includes("int"), "int supported");
    check(shapes.includes("float"), "float supported");
    check(shapes.includes("vec2"), "vec2 supported");
    check(shapes.includes("mat4|vec4"), "mat4 plus vec4 supported");
  },
});

// ===========================================================================
// linkage
// ===========================================================================

cases.push({
  group: "linkage",
  name: "binds each overload to its own provider and emits a real function group",
  run(check) {
    const linked = scalarVectorGraph().link("main");
    const source = linked.code;
    check(/void main\(\)/.test(source), "linked shader has a main entry");
    check(
      countMatches(source, /float\s+\w*shade\s*\(float/g) >= 1 &&
        countMatches(source, /vec3\s+\w*shade\s*\(vec3/g) >= 1,
      "both overload wrappers are emitted"
    );
    check(
      !/#define\s+\w*shade\b/.test(source),
      "no global macro alias shadows the whole overload group"
    );
    check(
      /scalar\(float x\)[\s\S]*return x \* 2\.0/.test(source) &&
        /vector\(vec3 x\)[\s\S]*x \+ vec3/.test(source),
      "both implementations are included"
    );
  },
});

cases.push({
  group: "linkage",
  name: "executes scalar and vector overloads against expected outputs",
  run(check) {
    const linked = scalarVectorGraph().link("main");
    // scalar: shade(2.0) = 4.0 ; vector: shade(1,2,3) = (2,4,6)
    const ok = execute(linked.code, [4, 2, 4, 6], "ov-scalar-vector");
    check(ok === true, "CPU bridge verified every color component");
  },
});

cases.push({
  group: "linkage",
  name: "executes an out/inout overload combination",
  run(check) {
    const main =
      "void tweak(inout float x, out float y);" +
      "void tweak(inout vec3 x, out vec3 y);" +
      "void main(){" +
      "  float a = 3.0; float af;" +
      "  tweak(a, af);" +
      "  vec3 b = vec3(1.0,2.0,3.0); vec3 bf;" +
      "  tweak(b, bf);" +
      "  gl_FragColor = vec4(af, bf.x, a, bf.z);" +
      "}";
    const sg = load({
      sf: "void sf(inout float x, out float y){ x = x + 1.0; y = x * 2.0; }",
      sv: "void sv(inout vec3 x, out vec3 y){ x = x + vec3(1.0); y = x; }",
      main,
    });
    const linked = sg
      .shader()
      .require("sf")
      .require("sv")
      .pipe("main")
      .link("main");
    // af = (3+1)*2 = 8 ; bf.x = 2 ; a mutated to 4 ; bf.z = 4
    const ok = execute(linked.code, [8, 2, 4, 4], "ov-inout");
    check(ok === true, "inout mutation and out values propagate correctly");
    check(
      /void\s+\w*tweak\s*\(inout float/.test(linked.code) &&
        /void\s+\w*tweak\s*\(inout vec3/.test(linked.code),
      "both directional wrappers keep inout/out signatures"
    );
  },
});

cases.push({
  group: "linkage",
  name: "links overloads through a two-level isolate without cross-binding",
  run(check) {
    const sg = load({
      scalar: scalarSnippet,
      vector: vectorSnippet,
      inner: SCALAR_VECTOR_MAIN,
    });
    const factory = sg
      .shader()
      .isolate()
      .require("scalar")
      .require("vector")
      .isolate()
      .pipe("inner")
      .end()
      .end();
    const linked = factory.link("main");
    check(/void main\(\)/.test(linked.code), "nested isolate links to a main");
    check(
      countMatches(linked.code, /\w*shade\s*\(float/g) >= 1 &&
        countMatches(linked.code, /\w*shade\s*\(vec3/g) >= 1,
      "both overloads resolve through the nested isolates"
    );
    const ok = execute(linked.code, [4, 2, 4, 6], "ov-nested-isolate");
    check(ok === true, "nested isolate output matches expected values");
  },
});

cases.push({
  group: "linkage",
  name: "reuses one snippet across isolates with independent namespaces",
  run(check) {
    const sg = load({
      scalar: scalarSnippet,
      vector: vectorSnippet,
      inner: SCALAR_VECTOR_MAIN,
    });
    const factory = sg
      .shader()
      .isolate()
      .require("scalar")
      .require("vector")
      .pipe("inner")
      .end()
      .isolate()
      .require("scalar")
      .require("vector")
      .pipe("inner")
      .end();
    const linked = factory.link("main");
    // Each reuse gets its own namespace: the scalar implementation is emitted
    // twice under distinct _sn_ namespaces rather than shared.
    const scalarImpls = countMatches(
      linked.code,
      /\w*scalar\(float x\)\s*\{\s*return x \* 2\.0;/g
    );
    check(scalarImpls === 2, "scalar implementation is independently namespaced twice");
    const vectorImpls = countMatches(
      linked.code,
      /\w*vector\(vec3 x\)\s*\{\s*return x \+ vec3/g
    );
    check(vectorImpls === 2, "vector implementation is independently namespaced twice");
    const namespaces = new Set((linked.code.match(/_sn_\d+_/g) || []).map((s) => s));
    check(namespaces.size >= 4, "each isolate owns separate namespaces");
  },
});

cases.push({
  group: "linkage",
  name: "fails at link time when an overload has no candidate",
  run(check) {
    // Only the scalar provider is supplied; the vec3 overload is missing.
    const sg = load({ scalar: scalarSnippet, main: SCALAR_VECTOR_MAIN });
    let threw = null;
    try {
      sg
        .shader()
        .require("scalar")
        .pipe("main")
        .link("main");
    } catch (e) {
      threw = e;
    }
    check(threw !== null, "missing candidate throws instead of partial shader");
    check(
      /vec3 shade\(vec3 x\)/.test(threw && threw.message),
      "error reports the concrete missing signature"
    );
  },
});

cases.push({
  group: "linkage",
  name: "fails at link time when candidate shapes do not match",
  run(check) {
    const sg = load({
      scalar: scalarSnippet,
      wrong: "vec4 wrong(vec4 x){ return x; }",
      main: SCALAR_VECTOR_MAIN,
    });
    let threw = null;
    try {
      sg
        .shader()
        .require("scalar")
        .require("wrong")
        .pipe("main")
        .link("main");
    } catch (e) {
      threw = e;
    }
    check(threw !== null, "shape mismatch throws at link time");
    check(
      /vec3 shade\(vec3 x\)/.test(threw && threw.message),
      "error names the expected overload signature"
    );
  },
});

cases.push({
  group: "linkage",
  name: "fails at link time when multiple candidates match one overload",
  run(check) {
    const sg = load({
      a: "float a(float x){ return x; }",
      b: "float b(float x){ return x + 1.0; }",
      vector: vectorSnippet,
      main: SCALAR_VECTOR_MAIN,
    });
    let threw = null;
    try {
      sg
        .shader()
        .require("a")
        .require("b")
        .require("vector")
        .pipe("main")
        .link("main");
    } catch (e) {
      threw = e;
    }
    check(threw !== null, "ambiguous candidates throw instead of guessing");
    check(
      /Ambiguous/.test(threw && threw.message) &&
        /float shade\(float x\)/.test(threw && threw.message),
      "error marks ambiguity and names the signature"
    );
  },
});

cases.push({
  group: "linkage",
  name: "routes array-length overloads to the correct implementations",
  run(check) {
    const code =
      "float pick(float a[2]);" +
      "float pick(float b[3]);" +
      "void main(){" +
      "  float x[2]; float y[3];" +
      "  gl_FragColor = vec4(pick(x), pick(y), 0.0, 0.0);" +
      "}";
    const sg = load({
      p2: "float p2(float a[2]){ return a[0]; }",
      p3: "float p3(float b[3]){ return b[1]; }",
      main: code,
    });
    const linked = sg
      .shader()
      .require("p2")
      .require("p3")
      .pipe("main")
      .link("main");
    check(
      /\w*pick\s*\(float a\[2\]\)/.test(linked.code) &&
        /\w*pick\s*\(float b\[3\]\)/.test(linked.code),
      "wrappers preserve distinct array lengths"
    );
    check(
      /\w*p2\(float a\[2\]\)/.test(linked.code) &&
        /\w*p3\(float b\[3\]\)/.test(linked.code),
      "each array overload is bound to its matching implementation"
    );
    check(
      !/#define\s+\w*pick\b/.test(linked.code),
      "array overloads use real functions, not a group-wide macro"
    );
  },
});

// ===========================================================================
// compat
// ===========================================================================

cases.push({
  group: "compat",
  name: "legacy single callback still links and executes",
  run(check) {
    const sg = load({
      twice: "float twice(float x){ return x * 2.0; }",
      main:
        "float shade(float x);" +
        "void main(){ gl_FragColor = vec4(shade(2.0)); }",
    });
    const linked = sg
      .shader()
      .require("twice")
      .pipe("main")
      .link("main");
    check(/void main\(\)/.test(linked.code), "single callback produces main");
    check(/twice/.test(linked.code), "provider implementation present");
    const ok = execute(linked.code, [4, 4, 4, 4], "compat-single");
    check(ok === true, "single callback output matches");
  },
});

cases.push({
  group: "compat",
  name: "preserves single-callback return/out adaptation",
  run(check) {
    const sg = load({
      imp: "void imp(float x, out float r){ r = x * 3.0; }",
      main:
        "float shade(float x);" +
        "void main(){ gl_FragColor = vec4(shade(2.0)); }",
    });
    const linked = sg
      .shader()
      .require("imp")
      .pipe("main")
      .link("main");
    check(
      /float\s+\w*shade\s*\(float x\)/.test(linked.code),
      "return-value adapter wrapper is generated"
    );
    // shade(2.0) -> imp writes r = 6.0, returned through the adapter.
    const ok = execute(linked.code, [6, 6, 6, 6], "compat-return-out");
    check(ok === true, "return/out adapter produces the expected value");
  },
});

cases.push({
  group: "compat",
  name: "keeps ordinary internal function overloading working",
  run(check) {
    const code =
      "float f(float x){ return x * 2.0; }" +
      "vec3 f(vec3 x){ return x + vec3(1.0); }" +
      "void main(){" +
      "  gl_FragColor = vec4(f(3.0), f(vec3(2.0,3.0,4.0)));" +
      "}";
    const sg = load({ main: code });
    const compiled = sg.shader().pipe("main").compile("main");
    check(
      /float\s+\w*f\(float x\)/.test(compiled.code) &&
        /vec3\s+\w*f\(vec3 x\)/.test(compiled.code),
      "internal overload group is retained"
    );
    // f(3.0) = 6 ; f(2,3,4) = (3,4,5)
    const ok = execute(compiled.code, [6, 3, 4, 5], "compat-internal-overload");
    check(ok === true, "internal overloads resolve to the right function");
  },
});

cases.push({
  group: "compat",
  name: "leaves uniform attribute and varying handling intact",
  run(check) {
    const code =
      "uniform float uScale;" +
      "attribute vec4 aPos;" +
      "varying vec3 vColor;" +
      "float shade(float x);" +
      "vec3 shade(vec3 x);" +
      "void main(){" +
      "  vColor = shade(vec3(aPos.xyz));" +
      "  gl_FragColor = vec4(shade(aPos.x * uScale), vColor, 1.0);" +
      "}";
    const sg = load({
      scalar: "float scalar(float x){ return x; }",
      vector: "vec3 vector(vec3 x){ return x; }",
      main: code,
    });
    const linked = sg
      .shader()
      .require("scalar")
      .require("vector")
      .pipe("main")
      .link("main");
    check(/uniform float/.test(linked.code), "uniform declaration retained");
    check(/attribute vec4/.test(linked.code), "attribute declaration retained");
    check(/varying vec3/.test(linked.code), "varying declaration retained");
    check(
      !!linked.uniforms && Object.keys(linked.uniforms).length >= 1,
      "uniform metadata still exported"
    );
  },
});
