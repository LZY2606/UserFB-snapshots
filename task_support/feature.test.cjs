/*!
 * Centralized regression for the JsRender CSP-safe offline-compile / runtime
 * entry. Run with:  node task_support/feature.test.cjs
 *
 * Coverage:
 *   1. Output parity between the legacy templates() path and the CSP path for
 *      every supported feature (get/escape, if/else, for, include, converters,
 *      registered custom tags, nested for/include, short-circuit logic, the
 *      full expression grammar, #index/#parent/#getIndex, named templates).
 *   2. Helper side-effect ordering parity.
 *   3. Error attribution parity (runtime errors) and offline rejection with
 *      template position for disallowed syntax.
 *   4. Artifact JSON round-tripping and load-time validation/forgery rejection.
 *   5. CSP lockdown: with Function and eval replaced by throwing functions,
 *      (re)load both the Node and browser entries and render artifacts restored
 *      from JSON, proving the page side performs no dynamic code generation.
 *   6. Both entries export the same capability surface; no second engine.
 */
"use strict";

const assert = require("node:assert/strict");
const path = require("node:path");

const ROOT = path.resolve(__dirname, "..");
const NODE_ENTRY = path.join(ROOT, "jsrender-node.js");
const BROWSER_ENTRY = path.join(ROOT, "jsrender.js");
const CSP_MODULE = path.join(__dirname, "jsrender-csp.js");

let passed = 0;
function check(label, fn) {
  fn();
  passed++;
  console.log("  ok - " + label);
}

// ---------------------------------------------------------------------------
// Build one fully-registered engine instance for parity comparisons.
// ---------------------------------------------------------------------------
function buildEngine() {
  const j = require(NODE_ENTRY);

  const calls = [];
  j.views.helpers({
    add: function (a, b) { return a + b; },
    mark: function (tag, value) { calls.push(tag + ":" + value); return value; },
    util: {
      mul: function (x) { return x * 3; },
      label: function (x) { return "u(" + x + ")"; }
    },
    echoThis: function () { return this && this.type ? "view:" + this.type : "no-view"; }
  });
  j.views.converters({
    upper: function (v) { return String(v).toUpperCase(); },
    wrap: function (v) { return "[" + v + "]"; }
  });
  j.views.tags({
    bold: function (v) { return "<b>" + v + "</b>"; },
    panel: {
      render: function () {
        const view = this.tagCtx.view;
        const parentType = view.parent ? view.parent.type : "top";
        return "P[" + parentType + "](" + this.tagCtx.render() + ")";
      }
    },
    outer: { render: function () { return "OUTER{" + this.tagCtx.render() + "}"; } },
    inner: { render: function () {
      return "INNER(" + this.tagCtx.view.ctx.parentTags.outer.tagName + ")";
    } }
  });
  j.views.templates("named", "[NAMED {{:name}}]");
  j.views.templates("signed", "~{{:name}}~");

  return { j: j, calls: calls };
}

const env = buildEngine();
const j = env.j;
const calls = env.calls;

// Render through both paths from one markup string. The CSP path always goes
// through a JSON round trip to prove artifacts are pure data.
function renderBoth(markup, data, context) {
  const legacy = j.templates(markup).render(data, context);
  const artifact = j.csp.compile(markup);
  const restored = JSON.parse(JSON.stringify(artifact));
  const cspTmpl = j.csp.loadTemplate(restored);
  const cspOut = cspTmpl.render(data, context);
  return { legacy: legacy, csp: cspOut, artifact: artifact, cspTmpl: cspTmpl };
}

const PARITY_CASES = [
  // plain value + HTML-escaped output, null/undefined -> ""
  ["Hello {{:name}} ({{>name}})", { name: "<A&B>" }],
  ["{{:missing}}|{{>also}}", {}],
  ["{{:n}}", { n: null }],
  ["{{:b}} {{:num}} {{:f}}", { b: true, num: 42, f: 1.5 }],
  // property paths, brackets
  ["{{:a.b.c}} {{:a.k[0]}} {{:a[\"q\"]}}", { a: { b: { c: 1 }, k: [9], q: "z" } }],
  // literals
  ["{{:null}}|{{:true}}|{{:false}}|{{:7}}|{{:2.5}}|{{:\"s\"}}", {}],
  // arithmetic / comparison / unary
  ["{{:a + b * 2}} {{:a - b}} {{:a % b}} {{:a / b}}", { a: 8, b: 3 }],
  ["{{:a === b}} {{:a !== b}} {{:a == b}} {{:a != b}}", { a: 1, b: "1" }],
  ["{{:a < b}} {{:a <= b}} {{:a > b}} {{:a >= b}}", { a: 1, b: 2 }],
  ["{{:!a}} {{:-b}} {{:+b}}", { a: 0, b: "5" }],
  // parentheses + precedence
  ["{{:(a + b) * 2}} {{:a + b * 2}}", { a: 1, b: 2 }],
  // logical short-circuit and ternary
  ["{{:a || b}} {{:a && b}}", { a: 0, b: 7 }],
  ["{{:a ? b : c}}", { a: 0, b: 1, c: 2 }],
  ["{{:a > 1 ? \"big\" : \"small\"}}", { a: 5 }],
  ["{{:a ? (b + 1) : (c - 1)}}", { a: 0, b: 2, c: 9 }],
  // helper calls (registry only), helper object methods, helper this=view
  ["{{:~add(a, b)}}", { a: 2, b: 5 }],
  ["{{:~util.mul(a)}} {{:~util.label(a)}}", { a: 4 }],
  ["{{:~echoThis()}}", {}],
  // nested helper calls and built-in context params (~root, ~tag)
  ["{{:~add(~mark('n', a), b)}}", { a: 2, b: 5 }],
  ["{{:~root.top}}", { top: "R" }],
  ["{{panel}}{{:~tag.tagName}}{{/panel}}", {}],
  // converters (one per tag - the supported scope; chained cvt:cvt: is an
  // undocumented legacy parser quirk where the inner converter is dropped)
  ["{{upper: name}}", { name: "ab" }],
  ["{{upper: missing}}", {}],
  // if / else-if / else
  ["{{if a}}A{{else b}}B{{else}}C{{/if}}", { a: 0, b: 1 }],
  ["{{if a}}A{{else b}}B{{else}}C{{/if}}", { a: 0, b: 0 }],
  ["{{if a && b}}Y{{else}}N{{/if}}", { a: 1, b: 0 }],
  ["{{if ~add(a, b) === 7}}seven{{/if}}", { a: 3, b: 4 }],
  // for with #index / #getIndex, nested for and #parent data
  ["{{for items}}<{{:#index}}:{{:v}}>{{/for}}", { items: [{ v: "x" }, { v: "y" }] }],
  ["{{for outer}}{{for inner}}[{{:#getIndex()}}:{{:x}}]{{/for}}{{/for}}",
    { outer: [{ inner: [{ x: 1 }, { x: 2 }] }, { inner: [{ x: 3 }] }] }],
  ["{{for a}}{{:#parent.data.loop}}-{{:#index}};{{/for}}", { loop: "L", a: [1, 2, 3] }],
  // include (registered named template) and for over a named template
  ["{{include tmpl=\"named\"/}}", { name: "Z" }],
  ["{{for a tmpl=\"signed\"/}}", { a: [{ name: "i" }, { name: "k" }] }],
  // registered custom tags, self-closing and block, nested in for
  ["{{bold name/}}", { name: "q" }],
  ["{{panel}}body {{:name}}{{/panel}}", { name: "q" }],
  ["{{for a}}{{:#index}}={{bold v/}};{{/for}}", { a: [{ v: "x" }, { v: "y" }] }],
  // nested for + include + custom tag together
  ["{{for groups}}{{include tmpl=\"named\"/}}{{for items}}{{bold v/}}{{/for}}{{/for}}",
    { groups: [{ name: "g", items: [{ v: 1 }, { v: 2 }] }] }],
  // block custom tag wrapping a nested include
  ["{{panel}}{{include tmpl=\"named\"/}}{{/panel}}", { name: "q" }],
  // parent view / parent tag context consistency with custom tags
  ["{{outer}}{{inner/}}{{/outer}}", {}],
  ["{{outer}}{{for a}}{{:~echoThis()}}{{/for}}{{/outer}}", { a: [1] }],
  ["{{for a}}{{for b}}{{:#parent.parent.type}}|{{:#getIndex()}}{{/for}}{{/for}}",
    { a: [{ b: [1] }] }],
  // #view / #root / #data
  ["{{:#view.type}} {{:#root.top}} {{:#data.mid}}", { top: "T", mid: "M" }],
  // onError fallback for a failing path
  ["{{:a.b onError=\"FALLBACK\"}}", {}],
  ["{{>a.b onError=\"ESCAPED\"}}", {}]
];

console.log("1) Output parity (legacy vs CSP, JSON-restored artifacts)");
for (const [markup, data] of PARITY_CASES) {
  check(markup, function () {
    const r = renderBoth(markup, data);
    assert.equal(r.csp, r.legacy);
  });
}

console.log("1b) Context helpers, scoped resources and array iteration parity");
check("render-time context helper (~foo) matches", function () {
  const markup = "{{:~local(a)}} {{:~title}}";
  const ctx = { local: function (x) { return "L" + x; }, title: "Director" };
  const r = renderBoth(markup, { a: 7 }, ctx);
  assert.equal(r.csp, r.legacy);
});
check("template-scoped tags/helpers/converters resolve through the registries", function () {
  const markup = "{{localtag v/}} {{:~localh(v)}} {{loconv: v}}";
  const resources = {
    tags: { localtag: function (v) { return "T[" + v + "]"; } },
    helpers: { localh: function (v) { return "H(" + v + ")"; } },
    converters: { loconv: function (v) { return "C{" + v + "}"; } }
  };
  const legacy = j.templates(Object.assign({ markup: markup }, resources)).render({ v: "z" });
  const cspTmpl = j.csp.loadTemplate(JSON.parse(JSON.stringify(j.csp.compile(markup))), resources);
  assert.equal(cspTmpl.render({ v: "z" }), legacy);
});
check("top-level array iteration and noIteration match", function () {
  const markup = "{{:#index}}:{{:v}} ";
  const arr = [{ v: 1 }, { v: 2 }];
  assert.equal(renderBoth(markup, arr).csp, renderBoth(markup, arr).legacy);
  const legacyNoIter = j.templates(markup).render(arr, true);
  const cspNoIter = j.csp.loadTemplate(JSON.parse(JSON.stringify(j.csp.compile(markup)))).render(arr, true);
  assert.equal(cspNoIter, legacyNoIter);
});
check("named templates embedded in the artifact need no global registration", function () {
  const art = j.csp.compile('{{include tmpl="card"/}}', {
    templates: { card: "<CARD>{{:name}}</CARD>" }
  });
  const out = j.csp.loadTemplate(JSON.parse(JSON.stringify(art))).render({ name: "Ada" });
  assert.equal(out, "<CARD>Ada</CARD>");
});
check("custom delimiters are honored by both paths", function () {
  j.views.settings.delimiters("[[", "]]", "#");
  try {
    const simple = "Hi [[:name]] [[>name]]";
    assert.equal(
      j.csp.loadTemplate(JSON.parse(JSON.stringify(j.csp.compile(simple)))).render({ name: "<b>" }),
      j.templates(simple).render({ name: "<b>" })
    );
    const block = "[[for a]][[:#index]]=[[:v]];[[/for]]";
    const data = { a: [{ v: 1 }, { v: 2 }] };
    assert.equal(
      j.csp.loadTemplate(JSON.parse(JSON.stringify(j.csp.compile(block)))).render(data),
      j.templates(block).render(data)
    );
  } finally {
    j.views.settings.delimiters("{{", "}}", "^");
  }
});

console.log("2) Artifacts are pure, versioned JSON data");
check("artifact is JSON-round-trippable and versioned", function () {
  const r = renderBoth("{{for a}}{{if b}}{{:x}}{{else}}{{:y}}{{/if}}{{/for}}",
    { a: [{ b: 1, x: "p", y: "q" }] });
  assert.equal(r.artifact.v, j.csp.version);
  assert.deepEqual(JSON.parse(JSON.stringify(r.artifact)), r.artifact);
  // No function source or executable text hidden in the artifact.
  const json = JSON.stringify(r.artifact);
  assert.doesNotMatch(json, /function|=>|new Function|eval/);
});

console.log("3) Helper side-effect ordering parity");
check("short-circuit and argument evaluation order match", function () {
  const markup = "{{if ~mark('a', a) && ~mark('b', b) || ~mark('c', c)}}{{/if}}" +
    "{{:~mark('d', ~add(1, 2))}}";
  const data = { a: 1, b: 0, c: 3 };

  calls.length = 0;
  j.templates(markup).render(data);
  const legacyOrder = calls.slice();

  calls.length = 0;
  const art = j.csp.compile(markup);
  j.csp.loadTemplate(JSON.parse(JSON.stringify(art))).render(data);
  const cspOrder = calls.slice();

  assert.deepEqual(cspOrder, legacyOrder);
  assert.ok(legacyOrder.length > 0);
});

console.log("4) Runtime error attribution parity");
check("missing nested path throws equivalent errors in both paths", function () {
  const markup = "{{for a}}{{:b.c}}{{/for}}";
  const data = { a: [{ b: null }] };
  let legacyErr, cspErr;
  try { j.templates(markup).render(data); } catch (e) { legacyErr = e; }
  try {
    j.csp.loadTemplate(JSON.parse(JSON.stringify(j.csp.compile(markup)))).render(data);
  } catch (e) { cspErr = e; }
  assert.ok(legacyErr && cspErr);
  assert.equal(cspErr.message, legacyErr.message);
});

console.log("5) Offline rejection of unsupported syntax (with template position)");
const OFFLINE_ERRORS = [
  ["{{:a = 1}}", /assignment/],
  ["{{:a++}}", /mutation/],
  ["{{:--a}}", /mutation/],
  ["{{:a.foo()}}", /only registered helpers/],
  ["{{:a(b)}}", /only registered helpers/],
  ["{{:new Date()}}", /constructor/],
  ["{{:a.constructor}}", /constructor/],
  ["{{:a['constructor']}}", /constructor/],
  ["{{* x }}", /code tags/],
  ["{^{a/}}", /data-bound/],
  ["{{:a + }}", /unexpected token/],
  ["{{:(a}}", /expected '\)'/],
  ["{{if a}}", /unclosed/],
  ["{{/if}}", /unmatched or missing/]
];
for (const [markup, re] of OFFLINE_ERRORS) {
  check("reject " + markup, function () {
    let err;
    try { j.csp.compile(markup); } catch (e) { err = e; }
    assert.ok(err, "expected a compile error");
    assert.equal(err.csp, true);
    assert.match(err.message, re);
    assert.match(err.message, /line \d+, col \d+|^CSP compile error/);
  });
}
check("position points at the offending line in a multi-line template", function () {
  let err;
  try { j.csp.compile("line1\nline2\n  {{:a.foo()}}"); } catch (e) { err = e; }
  assert.ok(err);
  assert.match(err.message, /line 3, col 6/); // column points at the disallowed call '('
});

console.log("6) Load-time validation rejects forged artifacts");
const FORGERIES = [
  { v: 99, nodes: [] },
  { v: 1, nodes: "nope" },
  { v: 1, nodes: [{ t: "text", v: 5 }] },
  { v: 1, nodes: [{ t: "get", e: [[999, null]] }] },
  { v: 1, nodes: [{ t: "get", e: [[j.csp.OP.LIT, { x: 1 }]] }] },
  { v: 1, nodes: [{ t: "get", e: [[j.csp.OP.CTX, "bad name!"]] }] },
  { v: 1, nodes: [{ t: "get", e: [[j.csp.OP.GET, "constructor"]] }] },
  { v: 1, nodes: [{ t: "get", e: [[j.csp.OP.JMPF, 99]] }] },
  { v: 1, nodes: [{ t: "get", e: [[j.csp.OP.BIN, "**"]] }] },
  { v: 1, nodes: [{ t: "evil", e: [] }] },
  { v: 1, nodes: [{ t: "tag", name: "no spaces", p: { args: [], props: {}, ctx: {} } }] }
];
FORGERIES.forEach(function (fake, i) {
  check("forgery #" + i + " rejected", function () {
    assert.throws(function () { j.csp.loadTemplate(fake); }, /CSP compile error/);
  });
});
check("forged constructor/process chain cannot be smuggled through opcodes", function () {
  const evil = {
    v: 1,
    nodes: [{
      t: "get",
      e: [[j.csp.OP.DATA, null], [j.csp.OP.GET, "constructor"], [j.csp.OP.GET, "constructor"]]
    }]
  };
  assert.throws(function () { j.csp.loadTemplate(evil); }, /forbidden|invalid property/);
});
check("forged programs cannot call data/view object functions (registry origin enforced)", function () {
  const O = j.csp.OP;
  const callAttacks = [
    [[O.DATA, null], [O.GET, "x"], [O.CALL, 0]],                 // data.x()
    [[O.DATA, null], [O.LIT, "toString"], [O.GETX, null], [O.CALL, 0]], // data["toString"]()
    [[O.VIEW, null], [O.GET, "get"], [O.CALL, 0]],               // view.get()
    [[O.CTX, "add"], [O.GET, "fn"], [O.CALL, 0]],                // helper.fn() via plain CALL
    [[O.DATA, null], [O.CALLM, ["foo", 0]]],                     // method call on data
    [[O.CALL, 0]],                                               // stack underflow
    [[O.LIT, 1], [O.LIT, 2]],                                    // two result values
    [[O.LIT, 1], [O.JMP, 3], [O.LIT, 2], [O.BIN, "+"]]           // unbalanced jump
  ];
  for (const program of callAttacks) {
    assert.throws(function () {
      j.csp.loadTemplate({ v: 1, nodes: [{ t: "get", e: program }] });
    }, /call target|method receiver|underflow|unbalanced|malformed/);
  }
  // A genuine registry helper call still loads and renders.
  const legit = j.csp.loadTemplate({
    v: 1,
    nodes: [{ t: "get", e: [[O.CTX, "add"], [O.LIT, 2], [O.LIT, 3], [O.CALL, 2]] }]
  });
  assert.equal(legit.render({}), "5");
});
check("loadTemplate also accepts a JSON string", function () {
  const tmpl = j.csp.loadTemplate(JSON.stringify(j.csp.compile("{{:a}}")));
  assert.equal(tmpl.render({ a: "z" }), "z");
});

// ---------------------------------------------------------------------------
// 7) CSP lockdown: Function and eval always throw, then (re)load each entry
//    and render artifacts restored from JSON. Mirrors a strict-CSP page.
// ---------------------------------------------------------------------------
console.log("7) Strict-CSP lockdown (Function/eval throw, JSON-restored artifacts)");

// Precompile offline (before lockdown) and persist as pure JSON text. Named
// templates are also artifacts; under lockdown they are registered as ready
// CSP template objects (no Function) rather than compiled from markup.
const OFFLINE_TEMPLATES = {
  all: "{{for groups}}{{include tmpl=\"named\"/}}" +
       "{{for items}}<{{:#getIndex()}}:{{upper: v}}>{{bold v/}}{{/for}}{{/for}}",
  logic: "{{if a && b}}Y{{else c || d}}M{{else}}N{{/if}} {{:a ? b : c}}",
  escape: "{{:title}} - {{>title}}",
  helper: "{{:~add(a, b)}} {{:~util.mul(a)}}"
};
const offlineJson = (function () {
  const out = {};
  for (const key in OFFLINE_TEMPLATES) {
    out[key] = JSON.stringify(j.csp.compile(OFFLINE_TEMPLATES[key]));
  }
  out.named = JSON.stringify(j.csp.compile("[NAMED {{:name}}]"));
  return out;
})();

const DATA = {
  title: "<x>", a: 1, b: 0, c: 0, d: 1,
  groups: [{ name: "g1", items: [{ v: "a" }, { v: "b" }] }]
};

function registerLockedResources(locked) {
  // Registrations hold plain data/functions; none generate code.
  locked.views.helpers({
    add: function (a, b) { return a + +b; },
    util: { mul: function (x) { return x * 3; } }
  });
  locked.views.converters({ upper: function (v) { return String(v).toUpperCase(); } });
  locked.views.tags({ bold: function (v) { return "<b>" + v + "</b>"; } });
  // Named template registered from a JSON artifact (no legacy compile/Function).
  locked.templates("named", locked.csp.loadTemplate(JSON.parse(offlineJson.named)));
}

function withLockdown(fn) {
  const RealFunction = global.Function;
  const realEval = global.eval;
  function denied() { throw new Error("CSP_DENY_DYNAMIC_CODE"); }
  global.Function = new Proxy(denied, {
    apply: function () { throw new Error("CSP_DENY_DYNAMIC_CODE"); },
    construct: function () { throw new Error("CSP_DENY_DYNAMIC_CODE"); },
    get: function (t, p) { if (p === Symbol.toPrimitive) return undefined; return t[p]; }
  });
  global.eval = function () { throw new Error("CSP_DENY_DYNAMIC_CODE"); };
  try {
    return fn();
  } finally {
    global.Function = RealFunction;
    global.eval = realEval;
  }
}

function freshRequire(file) {
  delete require.cache[require.resolve(file)];
  return require(file);
}

function renderAllLocked(locked) {
  const results = {};
  for (const key in offlineJson) {
    if (key === "named") { continue; }
    const tmpl = locked.csp.loadTemplate(JSON.parse(offlineJson[key]));
    results[key] = tmpl.render(DATA);
  }
  return results;
}

function lockdownForNodeEntry() {
  return withLockdown(function () {
    const locked = freshRequire(NODE_ENTRY);
    registerLockedResources(locked);

    // Legacy path remains unavailable under lockdown (the original CSP gap).
    assert.throws(function () { locked.templates("{{:a}}"); }, /CSP_DENY_DYNAMIC_CODE/);

    const results = renderAllLocked(locked);
    assert.equal(locked.csp.version, j.csp.version);
    return results;
  });
}

function lockdownForBrowserEntry() {
  return withLockdown(function () {
    globalThis.window = globalThis; // browser entry attaches to window
    const exported = freshRequire(BROWSER_ENTRY);
    const locked = typeof exported === "function" ? exported(null) : exported;
    registerLockedResources(locked);

    assert.throws(function () { locked.templates("{{:a}}"); }, /CSP_DENY_DYNAMIC_CODE/);
    return renderAllLocked(locked);
  });
}

let nodeResults, browserResults;
check("Node entry renders JSON artifacts with Function/eval throwing", function () {
  nodeResults = lockdownForNodeEntry();
  assert.ok(nodeResults.all.indexOf("[NAMED g1]") >= 0);
  assert.ok(nodeResults.all.indexOf("<b>a</b>") >= 0);
});
check("browser entry renders the same JSON artifacts under lockdown", function () {
  browserResults = lockdownForBrowserEntry();
  assert.deepEqual(browserResults, nodeResults);
});

console.log("7b) Plain <script> browser global under a VM with Function/eval denied");
check("window.jsrender.csp works as a global with no CommonJS available", function () {
  const fs = require("node:fs");
  const vm = require("node:vm");
  function makeSandbox(denyCodegen) {
    const box = {
      console: console,
      document: { getElementById: function () { return null; } },
      encodeURI: encodeURI,
      Error: Error, Array: Array, Object: Object, JSON: JSON, String: String,
      RegExp: RegExp, parseInt: parseInt, parseFloat: parseFloat, isNaN: isNaN
    };
    box.window = box;
    box.globalThis = box;
    if (denyCodegen) {
      box.Function = function () { throw new Error("CSP_DENY_DYNAMIC_CODE"); };
      box.eval = function () { throw new Error("CSP_DENY_DYNAMIC_CODE"); };
    }
    vm.createContext(box);
    return box;
  }
  const browserCode = fs.readFileSync(BROWSER_ENTRY, "utf8");

  // Offline compile happens in a normal (non-locked) context.
  const offlineBox = makeSandbox(false);
  vm.runInContext(browserCode, offlineBox);
  const offline = offlineBox.window.jsrender;
  const artifactJson = JSON.stringify(offline.csp.compile(
    "{{upper: name}} {{for xs}}{{bold v/}}{{/for}}"));

  // The page context has Function/eval denied and only receives JSON text.
  const pageBox = makeSandbox(true);
  pageBox.__artifact__ = artifactJson;
  vm.runInContext(browserCode, pageBox);
  const page = pageBox.window.jsrender;
  assert.ok(page.csp, "global jsrender.csp present");
  page.views.converters({ upper: function (v) { return String(v).toUpperCase(); } });
  page.views.tags({ bold: function (v) { return "<b>" + v + "</b>"; } });
  const restored = vm.runInContext("JSON.parse(__artifact__)", pageBox);
  const rendered = page.csp.loadTemplate(restored).render({ name: "ab", xs: [{ v: "x" }] });
  assert.equal(rendered, "AB <b>x</b>");
  assert.throws(function () { page.templates("{{:a}}"); }, /CSP_DENY_DYNAMIC_CODE/);
});

console.log("8) Both entries expose the identical CSP capability surface");
check("csp object shape matches across entries and the standalone module", function () {
  const nodeApi = require(NODE_ENTRY).csp;
  globalThis.window = globalThis;
  const browserApi = (function () {
    const exported = freshRequire(BROWSER_ENTRY);
    return typeof exported === "function" ? exported(null).csp : exported.csp;
  })();
  const standalone = require(CSP_MODULE)(require(NODE_ENTRY).views);
  const keys = ["version", "compile", "loadTemplate", "compileProgram", "runProgram",
    "validateArtifact", "OP"];
  for (const k of keys) {
    assert.ok(typeof nodeApi[k] !== "undefined", "node has " + k);
    assert.ok(typeof browserApi[k] !== "undefined", "browser has " + k);
    assert.ok(typeof standalone[k] !== "undefined", "standalone has " + k);
  }
  assert.equal(browserApi.version, nodeApi.version);
  assert.deepEqual(Object.keys(browserApi.OP).sort(), Object.keys(nodeApi.OP).sort());
});

console.log("\nAll " + passed + " checks passed.");
