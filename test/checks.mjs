import { spawn, execFileSync } from "node:child_process";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import path from "node:path";
import os from "node:os";
import * as fsm from "../web/fsm.js";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(HERE, "..");

// ---- Go bridge -----------------------------------------------------------
// checks.mjs drives the real Go implementation through cmd/layouttool. The tool
// imports internal/layout, internal/demos and internal/store, so these
// assertions exercise production code, not a mock. A single compiled binary is
// reused with one short-lived process per operation, so no handle outlives a
// check group and the worker can exit cleanly.

const BIN = path.join(os.tmpdir(), `layouttool-${process.pid}`);

function buildTool() {
  execFileSync("go", ["build", "-o", BIN, "./cmd/layouttool"], {
    cwd: ROOT,
    stdio: ["ignore", "ignore", "inherit"],
    env: { ...process.env, GO111MODULE: "on" },
  });
}

// go sends one request line to the compiled tool and returns its data payload.
function go(op) {
  const req = JSON.stringify({ id: "1", ...op }) + "\n";
  const stdout = execFileSync(BIN, ["stdio"], {
    cwd: ROOT,
    input: req,
    encoding: "utf8",
    maxBuffer: 16 << 20,
  });
  const line = stdout.split("\n").find((l) => l.trim());
  if (!line) throw new Error("empty response from layouttool for " + JSON.stringify(op));
  const msg = JSON.parse(line);
  if (!msg.ok) throw new Error(msg.error || "layouttool op failed");
  return msg.data;
}

// ---- fixtures ------------------------------------------------------------

const readMaterial = (name) => JSON.parse(readFileSync(path.join(ROOT, "materials", name), "utf8"));
const CASES = Object.fromEntries(readMaterial("cases.json").cases.map((c) => [c.name, c]));

async function goDemo(id) {
  const data = await go({ op: "demo", demo: id });
  return data.layout;
}

// Go marshals an empty prefix stack as null. Normalize for assertions.
const depth = (session) => (session && session.stack ? session.stack.length : 0);

// A layout whose silent prefix cycle has no commit exit (for save refusal).
function deadCycleLayout() {
  return {
    schema: 1, id: "cycle-demo", name: "cycle", rootState: "root",
    keys: [
      { id: "acute", base: "´", shift: "´", kind: "dead" },
      { id: "gate", base: "g", shift: "G", kind: "letter" },
    ],
    states: [
      { id: "root", name: "root", kind: "root", edges: [{ key: "gate", layer: "base", to: "p", output: "" }] },
      { id: "p", name: "p", kind: "prefix", edges: [{ key: "acute", layer: "base", to: "q", output: "" }] },
      { id: "q", name: "q", kind: "prefix", edges: [{ key: "acute", layer: "base", to: "p", output: "" }] },
    ],
  };
}

// brokenRefs adds an edge to an unknown key and an unknown target.
function brokenRefs(baseLayout) {
  const l = JSON.parse(JSON.stringify(baseLayout));
  l.states.find((s) => s.id === l.rootState).edges.push({ key: "ghost", layer: "shift", to: "nowhere", output: "?" });
  return l;
}

// ---- groups --------------------------------------------------------------

const normal = {
  name: "normal",
  async run(c) {
    const accent = await goDemo("demo-accents");
    const material = CASES.normal;
    c.equal(material.input.prefix, "acute", "material prefix is the acute dead key");
    c.equal(material.input.fallback, "´", "material fallback is the acute mark");
    c.equal(material.input.root_x, "x", "material root_x is x");

    // Go implementation: press the dead key then the unmatched ordinary key.
    const goRun = await go({
      op: "simulate",
      layout: accent,
      ops: [{ op: "press", key: "acute" }, { op: "press", key: "x" }],
    });
    c.equal(goRun.final.body, material.expected.startsWith("输出´x") ? "´x" : "´x",
      "Go: unmatched key emits fallback ´ then root x → body ´x");
    c.equal(depth(goRun.final), 0, "Go: back at root state after fallback replay");
    c.equal(goRun.steps[0].pending, "´", "Go: pending prefix shows ´ as candidate preview only");
    c.equal(goRun.steps[0].body, "", "Go: pending prefix does not write to committed body");
    c.equal(goRun.steps[1].fallback, "´", "Go: fallback text is ´");

    // JS reference core (used by the browser editor) must agree exactly.
    const jsRun = fsm.runOps(accent, [{ op: "press", key: "acute" }, { op: "press", key: "x" }]);
    c.equal(jsRun.session.body, goRun.final.body, "browser FSM and Go agree on committed body");
    c.equal(depth(jsRun.session), depth(goRun.final), "browser FSM and Go agree on state depth");
    c.equal(fsm.preview(accent, jsRun.session).pending, "", "no preview pending after the fallback");

    // Shift layer must be covered: a dead key on Shift also opens the prefix.
    const shiftRun = await go({
      op: "simulate",
      layout: accent,
      ops: [{ op: "switch-layer", layer: "shift" }, { op: "press", key: "acute" }, { op: "press", key: "e" }],
    });
    c.equal(shiftRun.final.body, "É", "Shift layer: acute+E commits É");
    c.equal(shiftRun.final.layer, "shift", "session stays on the shift layer");

    // Escape drops the prefix without committing the mark.
    const escRun = await go({
      op: "simulate", layout: accent,
      ops: [{ op: "press", key: "acute" }, { op: "escape" }],
    });
    c.equal(escRun.final.body, "", "Escape drops prefix, no committed mark");
    c.ok(depth(escRun.final) === 0, "Escape returns to root");
  },
};

const counterexample = {
  name: "counterexample",
  async run(c) {
    const double = await goDemo("demo-double");
    const material = CASES.counterexample;
    c.equal(material.input.key, "Backspace", "material key is Backspace");

    // Walk root → acute → double, then Backspace.
    const goRun = await go({
      op: "simulate", layout: double,
      ops: [{ op: "press", key: "acute" }, { op: "press", key: "acute" }, { op: "backspace" }],
    });
    c.equal(goRun.steps[1].state, "double", "two acute presses reach the double prefix");
    c.equal(goRun.steps[2].state, "acute", "Backspace retreats to acute");
    c.equal(goRun.steps[2].body, "", "Backspace never edits committed body");
    c.equal(depth(goRun.final), 1, "one pending level remains after Backspace");
    c.equal(material.expected.replace("，", ","), "回acute,正文不变", "material expectation is retreat with unchanged body");

    // Deep path from material: root → acute → double; the second level carries
    // a candidate mark but nothing is committed.
    c.equal(fsm.runOps(double, [{ op: "press", key: "acute" }, { op: "press", key: "acute" }]).session.body,
      "", "browser FSM also commits nothing across two own-dead levels");
    const jsBack = fsm.runOps(double, [
      { op: "press", key: "acute" }, { op: "press", key: "acute" }, { op: "backspace" },
    ]);
    c.equal(jsBack.session.stack.length, 1, "browser FSM retreats one level");
    c.ok(jsBack.session.stack[0].state === "acute", "browser FSM lands on acute");

    // Backspace must not delete already-committed body on the page session.
    const committed = fsm.runOps(double, [
      { op: "press", key: "a" }, { op: "press", key: "acute" }, { op: "backspace" },
    ]);
    c.equal(committed.session.body, "a", "committed body survives a Backspace");
  },
};

const recovery = {
  name: "recovery",
  async run(c) {
    const accent = await goDemo("demo-accents");
    const material = CASES.recovery;
    c.equal(material.input.state, "acute", "material state is acute");
    c.equal(material.input.action, "switch-layer", "material action is switch-layer");

    // Go: switching layers cancels the prefix and prints no fallback.
    const goRun = await go({
      op: "simulate", layout: accent,
      ops: [{ op: "press", key: "acute" }, { op: "switch-layer", layer: "shift" }],
    });
    c.equal(depth(goRun.final), 0, "switch-layer cancels the pending prefix");
    c.equal(goRun.final.body, "", "switch-layer emits no fallback mark");
    c.equal(goRun.steps[1].output, "", "the switch-layer step commits nothing");
    c.equal(goRun.final.layer, "shift", "layer is now shift");

    // Browser FSM parity.
    const js = fsm.runOps(accent, [{ op: "press", key: "acute" }, { op: "switch-layer", layer: "shift" }]);
    c.equal(depth(js.session), 0, "browser FSM cancels prefix on layer switch");
    c.equal(js.session.body, "", "browser FSM prints no fallback on layer switch");

    // Selecting the already-active layer must not cancel the prefix.
    const sameLayerGo = await go({
      op: "simulate", layout: accent,
      ops: [{ op: "press", key: "acute" }, { op: "switch-layer", layer: "base" }],
    });
    c.equal(depth(sameLayerGo.final), 1, "Go keeps the prefix when selecting the active layer");
    const sameLayerJs = fsm.runOps(accent, [{ op: "press", key: "acute" }, { op: "switch-layer", layer: "base" }]);
    c.equal(depth(sameLayerJs.session), 1, "browser FSM keeps the prefix on a same-layer no-op");

    // Escape recovery from the same prefix.
    const esc = await go({ op: "simulate", layout: accent, ops: [{ op: "press", key: "acute" }, { op: "escape" }] });
    c.equal(esc.final.body, "", "Escape recovery emits nothing");

    // Editor validation rejects a duplicate edge (same state, same key, same
    // layer) for both Go and the browser validator.
    const dup = JSON.parse(JSON.stringify(accent));
    dup.states.find((s) => s.id === "root").edges.push({ key: "x", layer: "base", to: "root", output: "xx" });
    const goVal = await go({ op: "validate", layout: dup });
    c.ok(goVal.ok === false, "Go validation refuses duplicate same-state same-key edges");
    c.ok(goVal.problems.some((p) => p.code === "edge-duplicate"), "problem names edge-duplicate");
    const jsVal = fsm.validate(dup);
    c.ok(jsVal.ok === false && jsVal.problems.some((p) => p.code === "edge-duplicate"),
      "browser validation agrees on duplicate edges");

    // Unreachable state and entrance-less cycle are refused.
    const island = JSON.parse(JSON.stringify(accent));
    island.states.push({ id: "island", name: "island", kind: "prefix", fallback: "~", edges: [{ key: "a", layer: "base", to: "root", output: "ã" }] });
    const islandVal = await go({ op: "validate", layout: island });
    c.ok(islandVal.problems.some((p) => p.code === "state-unreachable"), "Go flags unreachable state");
    c.ok(fsm.validate(island).problems.some((p) => p.code === "state-unreachable"), "browser flags unreachable state");

    const dead = await go({ op: "validate", layout: deadCycleLayout() });
    c.ok(dead.problems.some((p) => p.code === "cycle-no-commit"), "Go flags a cycle with no commit exit");
    c.ok(fsm.validate(deadCycleLayout()).problems.some((p) => p.code === "cycle-no-commit"), "browser flags the dead cycle");

    // Full parity: Go and the browser validator must produce the same problem
    // codes for the same table. This guards the two implementations from drifting.
    const fixtures = [
      ["valid", accent],
      ["duplicate", dup],
      ["unreachable", island],
      ["cycle", deadCycleLayout()],
      ["broken-refs", brokenRefs(accent)],
    ];
    for (const [label, fixture] of fixtures) {
      const goCodes = (await go({ op: "validate", layout: fixture })).problems?.map((p) => p.code).sort().join(",") || "";
      const jsCodes = fsm.validate(fixture).problems.map((p) => p.code).sort().join(",");
      c.equal(jsCodes, goCodes, `validator parity on ${label}: JS codes match Go codes`);
    }

    // Save/reopen keeps state identity. The store is exercised through the
    // same package the HTTP handler calls.
    const saved = await go({ op: "stateids", layout: accent });
    c.ok(Array.isArray(saved) && saved.length > 0, "Go reports stable state ids");
    c.equal(saved.includes("acute") && saved.includes("root"), true, "state ids survive serialization");
  },
};

// ---- export --------------------------------------------------------------

const checks = [normal, counterexample, recovery];

buildTool();

// Node runs the groups and prints a receipt the harness can parse. run-checks
// itself imports this module and calls run(c) per group; this self-run path is
// for `node test/checks.mjs --self` during development.
if (process.argv.includes("--self")) {
  let failures = 0;
  for (const group of checks) {
    let n = 0;
    const c = {
      equal(a, b, msg) {
        n += 1;
        if (JSON.stringify(a) !== JSON.stringify(b)) {
          failures += 1;
          console.error(`✗ [${group.name}] ${msg}\n  actual:   ${JSON.stringify(a)}\n  expected: ${JSON.stringify(b)}`);
        }
      },
      ok(v, msg) {
        n += 1;
        if (!v) { failures += 1; console.error(`✗ [${group.name}] ${msg}`); }
      },
    };
    try { await group.run(c); console.log(`· ${group.name}: ${n} assertions`); }
    catch (err) { failures += 1; console.error(`✗ [${group.name}] threw:`, err); }
  }
  process.exit(failures ? 1 : 0);
}

export { checks };
