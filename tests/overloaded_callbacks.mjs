/*
 * Overloaded callback tests.
 *
 * Identity = name + ordered parameter types (array length included, parameter
 * names excluded). Each case makes real assertions through `check`; the
 * execution cases compile and run the *generated* GLSL through the bounded
 * C++17 bridge and verify every output component (isfinite, then tolerance).
 */
import { load } from "../src/index.js";
import { parse } from "../src/glsl/parse.js";
import { resolveCallback } from "../src/glsl/signature.js";
import { execute } from "../task_support/glsl_cpu.mjs";

// Run generated GLSL and assert every expected component is finite and that
// the bridge's per-component isfinite + 1e-5 tolerance check passes.
function runShader(check, code, expected, label) {
  check(Array.isArray(expected) && expected.length === 4, "label setup: 4 outputs");
  check(
    expected.every(Number.isFinite),
    `${label}: expected values must all be finite`
  );
  check(typeof code === "string" && code.includes("void main"), `${label}: produced a main()`);
  const ok = execute(code, expected, label);
  check(ok === true, `${label}: generated GLSL executed with the expected outputs`);
}

function expectThrow(check, fn, fragments) {
  let threw = null;
  try {
    fn();
  } catch (e) {
    threw = e;
  }
  check(threw instanceof Error, "expected an error to be thrown");
  if (!threw) return;
  for (const frag of fragments) {
    check(threw.message.includes(frag), `error message includes ${JSON.stringify(frag)}: ${threw.message}`);
  }
}

export const cases = [];

/* ------------------------------------------------------------------ */
/* signatures: parsing, shape identity, merging and conflicts         */
/* ------------------------------------------------------------------ */

cases.push({
  group: "signatures",
  name: "scalar-and-vector-overloads-keep-separate-shapes",
  run(check) {
    const code =
      "float shade(float x);\nvec3 shade(vec3 x);\nvoid main(){gl_FragColor=vec4(shade(1.0),shade(vec3(1.0)));}";
    const { signatures } = parse("ov", code);
    const ext = signatures.external;
    check(ext.length === 2, "two external callback shapes are retained");
    check(ext[0].name === "shade" && ext[1].name === "shade", "both keep the real GLSL name");
    check(ext[0].outlet !== ext[1].outlet, "shape ports are unique");
    check(ext[0].key === "shade(float)" && ext[1].key === "shade(vec3)", "identity keys carry parameter types");
    check(ext.every((e) => e.overloaded === true), "both are marked overloaded");
    check(
      ext[0].shape.match !== ext[1].shape.match,
      "matching tokens distinguish the two shapes"
    );
  },
});

cases.push({
  group: "signatures",
  name: "duplicate-same-shape-prototypes-merge",
  run(check) {
    const code =
      "float shade(float x);\nfloat shade(float y);\nvoid main(){gl_FragColor=vec4(shade(1.0));}";
    const { signatures } = parse("dup", code);
    const ext = signatures.external;
    check(ext.length === 1, "repeated identical-shape declarations merge into one");
    check(ext[0].key === "shade(float)", "merged key is preserved");
    check(ext[0].overloaded === false, "a single shape is not treated as overloaded");
  },
});

cases.push({
  group: "signatures",
  name: "omitted-direction-equals-in-and-param-names-ignored",
  run(check) {
    const code =
      "void f(float x);\nvoid f(in float differentlyNamed);\nvoid main(){f(1.0);}";
    const { signatures } = parse("dir", code);
    const ext = signatures.external;
    check(ext.length === 1, "omitted direction and `in` are the same shape");
    check(ext[0].key === "f(float)", "parameter names are not part of identity");
  },
});

cases.push({
  group: "signatures",
  name: "return-type-conflict-is-not-an-overload",
  run(check) {
    const code = "float shade(float x);\nvec3 shade(float y);\nvoid main(){gl_FragColor=vec4(1.0);}";
    expectThrow(
      check,
      () => parse("retconflict", code),
      ["retconflict", "float shade(in float x)", "vec3 shade(in float y)"]
    );
  },
});

cases.push({
  group: "signatures",
  name: "direction-conflict-is-not-an-overload",
  run(check) {
    const code = "void f(in float x);\nvoid f(out float x);\nvoid main(){float a;f(a);}";
    expectThrow(
      check,
      () => parse("dirconflict", code),
      ["dirconflict", "void f(in float x)", "void f(out float x)"]
    );
  },
});

cases.push({
  group: "signatures",
  name: "array-length-is-part-of-the-type",
  run(check) {
    const code =
      "float pick(float a[2]);\nfloat pick(float a[3]);\nvoid main(){float x[2];float y[3];gl_FragColor=vec4(pick(x)+pick(y));}";
    const { signatures } = parse("arr", code);
    const ext = signatures.external;
    check(ext.length === 2, "different array lengths are different overloads");
    check(ext[0].key === "pick(float[2])", "length 2 is in the identity key");
    check(ext[1].key === "pick(float[3])", "length 3 is in the identity key");
    check(
      ext[0].shape.params[0].count === "2" && ext[1].shape.params[0].count === "3",
      "canonical shapes retain the constant lengths"
    );
  },
});

cases.push({
  group: "signatures",
  name: "supported-scalar-vector-matrix-types-parse",
  run(check) {
    const code =
      "int h(int a);\nvec2 h(vec2 a);\nvec4 h(mat3 m, vec4 a);\nvoid main(){gl_FragColor=h(mat3(1.0),vec4(1.0));}";
    const { signatures } = parse("types", code);
    const keys = signatures.external.map((e) => e.key).sort();
    check(keys.length === 3, "three distinct shapes parse");
    check(keys.includes("h(int)"), "int overload present");
    check(keys.includes("h(vec2)"), "vec2 overload present");
    check(keys.includes("h(mat3,vec4)"), "multi-argument matrix overload present");
  },
});

cases.push({
  group: "signatures",
  name: "duplicate-definition-of-one-shape-is-rejected",
  run(check) {
    const code =
      "float f(float x){return x;}\nfloat f(float y){return y;}\nvoid main(){gl_FragColor=vec4(f(1.0));}";
    expectThrow(check, () => parse("dupbody", code), [
      "dupbody",
      "Duplicate function definition",
      "float f(in float",
    ]);
  },
});

cases.push({
  group: "signatures",
  name: "partial-internal-definition-keeps-other-overload-external",
  run(check) {
    const code =
      "float shade(float x);\nvec3 shade(vec3 x){return x*2.0;}\nvoid main(){gl_FragColor=vec4(shade(1.0),shade(vec3(1.0)));}";
    const { signatures } = parse("partial", code);
    const ext = signatures.external;
    check(ext.length === 1, "only the undefined shape stays external");
    check(ext[0].key === "shade(float)", "the externally open shape is the scalar one");
    check(
      signatures.internal.some((s) => s.name === "shade"),
      "the defined vec3 shape is recorded as internal"
    );
  },
});

/* ------------------------------------------------------------------ */
/* linkage: graph binding, isolation, resolution and generated GLSL   */
/* ------------------------------------------------------------------ */

cases.push({
  group: "linkage",
  name: "scalar-and-vector-overloads-link-and-execute",
  run(check) {
    const code =
      "float shade(float x);\nvec3 shade(vec3 x);\nvoid main(){float a=shade(2.0);vec3 b=shade(vec3(1.0,2.0,3.0));gl_FragColor=vec4(a,b);}";
    const sg = load({
      scalar: "float scalar(float x){return x*2.0;}",
      vector: "vec3 vector(vec3 x){return x+vec3(1.0,2.0,3.0);}",
      main: code,
    });
    const s = sg.shader().require("scalar").require("vector").pipe("main").link("main");
    check(!/#define\s+\S*shade\b/.test(s.code), "no macro aliases the whole overload group");
    check(/float\s+\w*shade\s*\(\s*float/.test(s.code), "scalar overload function is emitted");
    check(/vec3\s+\w*shade\s*\(\s*vec3/.test(s.code), "vector overload function is emitted");
    // scalar: 2*2=4 ; vector: (1,2,3)+(1,2,3)=(2,4,6)
    runShader(check, s.code, [4, 2, 4, 6], "link_scalar_vector");
  },
});

cases.push({
  group: "linkage",
  name: "out-inout-overload-pair-executes-with-correct-binding",
  run(check) {
    const sg = load({
      fimpl: "void tweakf(inout float v, out float w){v=v*3.0;w=v+1.0;}",
      vimpl: "void tweakv(inout vec3 v, out vec3 w){v=v+vec3(1.0,2.0,3.0);w=v*2.0;}",
      main:
        "void tweak(inout float v, out float w);\nvoid tweak(inout vec3 v, out vec3 w);\nvoid main(){float a=2.0;float b;tweak(a,b);vec3 c=vec3(1.0,1.0,1.0);vec3 d;tweak(c,d);gl_FragColor=vec4(b,d);}",
    });
    const s = sg.shader().require("fimpl").require("vimpl").pipe("main").link("main");
    check(/void\s+\w*tweak\s*\([^)]*inout\s+float/.test(s.code), "float inout/out overload emitted");
    check(/void\s+\w*tweak\s*\([^)]*inout\s+vec3/.test(s.code), "vec3 inout/out overload emitted");
    // a*3=6 -> w=7 ; c+(1,2,3)=(2,3,4) -> *2=(4,6,8)
    runShader(check, s.code, [7, 4, 6, 8], "link_inout_pair");
  },
});

cases.push({
  group: "linkage",
  name: "array-length-overloads-match-by-shape-regardless-of-require-order",
  run(check) {
    const main =
      "float pick(float a[2]);\nfloat pick(float a[3]);\nvoid main(){float x[2];x[0]=1.0;x[1]=2.0;float y[3];y[0]=3.0;y[1]=4.0;y[2]=5.0;float r=pick(x)+pick(y);gl_FragColor=vec4(r);}";
    const mk = () =>
      load({
        p2: "float pick2(float a[2]){return a[0]+a[1];}",
        p3: "float pick3(float a[3]){return a[0]+a[1]+a[2];}",
        main,
      });
    for (const order of [
      ["p2", "p3"],
      ["p3", "p2"],
    ]) {
      const shader = mk().shader();
      for (const n of order) shader.require(n);
      const s = shader.pipe("main").link("main");
      // 1+2=3 and 3+4+5=12 -> 15
      runShader(check, s.code, [15, 15, 15, 15], "link_array_" + order.join("_"));
    }
    check(true, "both require orders resolved by shape");
  },
});

cases.push({
  group: "linkage",
  name: "two-layer-isolate-keeps-namespace-and-bindings",
  run(check) {
    const sg = load({
      scalar: "float scalar(float x){return x*2.0;}",
      vector: "vec3 vector(vec3 x){return x+vec3(1.0,2.0,3.0);}",
      inner:
        "float shade(float x);\nvec3 shade(vec3 x);\nvoid inner(float x, vec3 v, out float rf, out vec3 rv){rf=shade(x);rv=shade(v);}",
      outer:
        "void inner(float x, vec3 v, out float rf, out vec3 rv);\nvoid main(){float rf;vec3 rv;inner(5.0,vec3(1.0,1.0,1.0),rf,rv);gl_FragColor=vec4(rf,rv);}",
    });
    const innerFactory = sg.shader();
    innerFactory.isolate().require("scalar").require("vector").pipe("inner").end();
    const s = sg.shader().require(innerFactory).pipe("outer").link("main");
    // shade(5)=10 ; shade(vec3(1))=(2,3,4)
    runShader(check, s.code, [10, 2, 3, 4], "link_two_layer_isolate");
  },
});

cases.push({
  group: "linkage",
  name: "reused-fragment-keeps-separate-namespaces-and-results",
  run(check) {
    const sg = load({
      scalar: "float scalar(float x){return x*2.0;}",
      vector: "vec3 vector(vec3 x){return x+vec3(1.0,2.0,3.0);}",
      inner:
        "float shade(float x);\nvec3 shade(vec3 x);\nvoid inner(float x, vec3 v, out float rf, out vec3 rv){rf=shade(x);rv=shade(v);}",
      outer:
        "void inner(float x, vec3 v, out float rf, out vec3 rv);\nvoid main(){float rf;vec3 rv;inner(5.0,vec3(1.0,1.0,1.0),rf,rv);gl_FragColor=vec4(rf,rv);}",
    });
    const innerFactory = sg.shader();
    innerFactory.isolate().require("scalar").require("vector").pipe("inner").end();

    const reused = sg
      .shader()
      .isolate()
      .require(innerFactory)
      .end()
      .isolate()
      .require(innerFactory)
      .end()
      .pipe("outer");
    const s = reused.link("main");
    const namespaces = new Set(s.code.match(/_sn_\d+_/g) || []);
    check(namespaces.size >= 3, "reuse generates distinct namespaces, not one shared scope");
    check((s.code.match(/\w*shade\s*\(/g) || []).length >= 4, "both overload call/binding sites survive reuse");
    runShader(check, s.code, [10, 2, 3, 4], "link_reused_fragment");
  },
});

cases.push({
  group: "linkage",
  name: "missing-overload-implementation-fails-at-link-with-signature",
  run(check) {
    const sg = load({
      scalar: "float scalar(float x){return x*2.0;}",
      main:
        "float shade(float x);\nvec3 shade(vec3 x);\nvoid main(){gl_FragColor=vec4(shade(1.0),shade(vec3(1.0)));}",
    });
    expectThrow(
      check,
      () => sg.shader().require("scalar").pipe("main").link("main"),
      ["No matching callback", "vec3 shade(in vec3 x)", "main"]
    );
  },
});

cases.push({
  group: "linkage",
  name: "shape-mismatch-fails-at-link-with-both-signatures",
  run(check) {
    const sg = load({
      a3: "float a3(float a[3]){return a[0];}",
      b3: "float b3(float a[3]){return a[1];}",
      main:
        "float pick(float a[2]);\nfloat pick(float a[3]);\nvoid main(){float x[2];float y[3];gl_FragColor=vec4(pick(x)+pick(y));}",
    });
    expectThrow(
      check,
      () => sg.shader().require("a3").require("b3").pipe("main").link("main"),
      ["Shape mismatch", "float pick(in float[2] a)", "float[3]"]
    );
  },
});

cases.push({
  group: "linkage",
  name: "resolver-reports-missing-and-ambiguous-candidates-with-signatures",
  run(check) {
    const decl = {
      name: "shade",
      fragment: "main",
      shape: {
        name: "shade",
        ret: "float",
        proto: "float shade(in float x)",
        params: [{ spec: "float", quant: false, count: null, dir: 0 }],
        match: "ret:float|dir:0:float",
      },
    };
    const mk = (n, f) => ({
      name: n,
      fragment: f,
      shape: {
        name: n,
        ret: "float",
        params: [{ spec: "float", quant: false, count: null, dir: 0 }],
        match: "ret:float|dir:0:float",
      },
    });

    // No candidates at all -> concrete no-match signature error.
    expectThrow(check, () => resolveCallback(decl, []), [
      "No matching callback",
      "float shade(in float x)",
      "no callback implementations",
    ]);

    // Two distinct implementations with identical shapes -> ambiguous.
    expectThrow(
      check,
      () => resolveCallback(decl, [mk("a", "snippetA"), mk("b", "snippetB")]),
      ["Ambiguous callback resolution", "float shade(in float x)", "snippetA", "snippetB"]
    );

    // A unique conforming candidate resolves to that candidate (not by order).
    const unique = resolveCallback(decl, [
      mk("a", "snippetA"),
      {
        name: "c",
        fragment: "snippetC",
        shape: {
          name: "c",
          ret: "vec3",
          params: [{ spec: "vec3", quant: false, count: null, dir: 0 }],
          match: "ret:vec3|dir:0:vec3",
        },
      },
    ]);
    check(unique.name === "a", "the only shape-conforming candidate is selected");
  },
});

cases.push({
  group: "linkage",
  name: "plain-function-overloads-without-callbacks-execute",
  run(check) {
    const sg = load({
      main:
        "float twice(float x){return x*2.0;}\nvec3 twice(vec3 x){return x+vec3(1.0,2.0,3.0);}\nvoid main(){float a=twice(2.0);vec3 b=twice(vec3(0.0,0.0,0.0));gl_FragColor=vec4(a,b);}",
    });
    const s = sg.shader().pipe("main").link("main");
    runShader(check, s.code, [4, 1, 2, 3], "link_plain_overload");
  },
});

/* ------------------------------------------------------------------ */
/* compat: legacy single callbacks, adaptation and existing behaviour  */
/* ------------------------------------------------------------------ */

cases.push({
  group: "compat",
  name: "single-callback-still-uses-define-alias-and-executes",
  run(check) {
    const sg = load({
      twice: "float twice(float x){return x*2.0;}",
      main: "float shade(float x);\nvoid main(){gl_FragColor=vec4(shade(2.0));}",
    });
    const s = sg.shader().require("twice").pipe("main").link("main");
    check(/#define\s+\S*shade\s+\S+/.test(s.code), "legacy single callback keeps its #define alias");
    runShader(check, s.code, [4, 4, 4, 4], "compat_single_define");
  },
});

cases.push({
  group: "compat",
  name: "single-callback-return-out-adaptation-is-preserved",
  run(check) {
    // Provider returns a value; the declared callback uses an out parameter.
    const sg = load({
      provider: "float provider(vec3 color){return color.x*2.0;}",
      main:
        "void callback(in vec3 color, out float value);\nvoid main(){float v;callback(vec3(3.0,0.0,0.0),v);gl_FragColor=vec4(v);}",
    });
    const s = sg.shader().require("provider").pipe("main").link("main");
    check(s.code.includes("void main"), "link completes through an adaptation wrapper");
    runShader(check, s.code, [6, 6, 6, 6], "compat_out_adapt");
  },
});

cases.push({
  group: "compat",
  name: "uniform-attribute-varying-declarations-remain-available",
  run(check) {
    const code =
      "uniform float uf;\nattribute vec3 av;\nvarying vec4 vv;\nfloat shade(float x);\nvoid main(){gl_FragColor=vec4(shade(uf),av,vv.w);}";
    const sg = load({
      twice: "float twice(float x){return x*2.0;}",
      main: code,
    });
    const s = sg.shader().require("twice").pipe("main").link("main");
    check(/uniform\s+float\s+\w*uf/.test(s.code), "uniform survives linking");
    check(/attribute\s+vec3\s+\w*av/.test(s.code), "attribute survives linking");
    check(/varying\s+vec4\s+\w*vv/.test(s.code), "varying survives linking");
    check(s.code.includes("void main"), "main entry present");
  },
});

cases.push({
  group: "compat",
  name: "cached-snippet-reuse-clones-instead-of-sharing-state",
  run(check) {
    const sg = load({
      scalar: "float scalar(float x){return x*2.0;}",
      vector: "vec3 vector(vec3 x){return x+vec3(1.0,2.0,3.0);}",
      main:
        "float shade(float x);\nvec3 shade(vec3 x);\nvoid main(){gl_FragColor=vec4(shade(2.0),shade(vec3(1.0,2.0,3.0)));}",
    });
    // Fetching the same named snippet repeatedly must hand back independent
    // bound clones while still linking both overloads correctly.
    const first = sg.shader().fetch("main");
    const second = sg.shader().fetch("main");
    check(first !== second, "cached fetches return distinct snippet instances");
    const s = sg.shader().require("scalar").require("vector").pipe("main").link("main");
    runShader(check, s.code, [4, 2, 4, 6], "compat_cached_reuse");
  },
});
