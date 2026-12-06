// Pure finite-state reference core for the layout table. It mirrors
// internal/layout (Go) so the browser editor can preview instantly and the
// checks can assert browser/FSM parity without a DOM. Keep the two in lockstep.
//
// A layout is {schema, id, name, rootState, keys, states}. States hold edges
// {key, layer, to, output}. layer is "base" or "shift". An edge whose target is
// a prefix state and whose output is empty continues the prefix; otherwise it
// commits output.

export const LAYERS = ["base", "shift"];

export function findState(layout, id) {
  return layout.states.find((s) => s.id === id) || null;
}

export function findKey(layout, id) {
  return layout.keys.find((k) => k.id === id) || null;
}

export function keyText(key, layer) {
  if (!key) return "";
  if (layer === "shift" && key.shift) return key.shift;
  return key.base;
}

function isPrefix(layout, id) {
  const s = findState(layout, id);
  return Boolean(s && s.kind === "prefix");
}

function edgeFor(state, key, layer) {
  if (!state) return null;
  return state.edges.find((e) => e.key === key && e.layer === layer) || null;
}

function markFor(layout, targetId, key, layer) {
  const target = findState(layout, targetId);
  if (target && target.fallback) return target.fallback;
  return keyText(key, layer);
}

export function newSession() {
  return { stack: [], body: "", layer: "base" };
}

// normalSession accepts a session from the Go service, where an empty prefix
// stack serializes as null, and returns a stack that is always an array.
export function normalSession(session) {
  if (!session) return newSession();
  return {
    stack: Array.isArray(session.stack) ? session.stack.map((f) => ({ ...f })) : [],
    body: session.body || "",
    layer: session.layer || "base",
  };
}

export function currentState(session, layout) {
  const stack = session.stack || [];
  const n = stack.length;
  return n ? stack[n - 1].state : layout.rootState;
}

export function pendingText(session) {
  return (session.stack || []).map((f) => f.output || "").join("");
}

export function pendingFallback(session) {
  return (session.stack || []).map((f) => f.fallback || "").join("");
}

function rootPress(layout, key, layer) {
  const root = findState(layout, layout.rootState);
  const e = edgeFor(root, key.id, layer);
  if (!e) return { out: keyText(key, layer), frame: null };
  if (isPrefix(layout, e.to)) {
    const target = findState(layout, e.to);
    const mark = e.output || markFor(layout, e.to, key, layer);
    return { out: "", frame: { state: e.to, output: mark, fallback: (target && target.fallback) || mark } };
  }
  return { out: e.output, frame: null };
}

function cloneSession(session) {
  return {
    stack: (session.stack || []).map((f) => ({ ...f })),
    body: session.body,
    layer: session.layer,
  };
}

// apply advances one abstract op and returns {session, step}. Op kinds:
//   {op:"press", key}   {op:"backspace"}   {op:"escape"}
//   {op:"switch-layer", layer}
// The input session is never mutated.
export function apply(layout, session, op) {
  const s = normalSession(cloneSession(session));
  if (!s.layer) s.layer = "base";
  let output = "";
  let fallback = "";

  if (op.op === "press") {
    const key = findKey(layout, op.key);
    if (!key) throw new Error("unknown key: " + op.key);
    const layer = op.layer || s.layer;
    if (s.stack.length === 0) {
      const r = rootPress(layout, key, layer);
      s.body += r.out;
      s.stack = r.frame ? [r.frame] : [];
      output = r.out;
    } else {
      const top = s.stack[s.stack.length - 1];
      const from = findState(layout, top.state);
      if (!from) throw new Error("unknown state: " + top.state);
      const e = edgeFor(from, key.id, layer);
      if (!e) {
        fallback = pendingFallback(s);
        s.stack = [];
        const r = rootPress(layout, key, layer);
        s.body += fallback + r.out;
        s.stack = r.frame ? [r.frame] : [];
        output = fallback + r.out;
      } else if (isPrefix(layout, e.to)) {
        // Target is a prefix state: continue the prefix. The edge's text (or the
        // target's own fallback mark) is this level's pending candidate.
        const target = findState(layout, e.to);
        const mark = e.output || markFor(layout, e.to, key, layer);
        s.stack.push({ state: e.to, output: mark, fallback: (target && target.fallback) || mark });
      } else {
        s.body += e.output;
        s.stack = [];
        output = e.output;
      }
    }
  } else if (op.op === "backspace") {
    if (s.stack.length > 0) s.stack.pop();
  } else if (op.op === "escape") {
    s.stack = [];
  } else if (op.op === "switch-layer") {
    const target = op.layer || s.layer;
    if (target !== s.layer) s.stack = []; // only a real layer change cancels
    s.layer = target;
  } else {
    throw new Error("unknown op: " + op.op);
  }

  if (s.layer !== "base" && s.layer !== "shift") throw new Error("unknown layer: " + s.layer);
  const step = {
    state: currentState(s, layout),
    body: s.body,
    pending: pendingText(s),
    output,
  };
  if (fallback) step.fallback = fallback;
  return { session: s, step };
}

export function preview(layout, session) {
  const out = {
    pending: "", fallback: "", state: currentState(session, layout),
    candidates: [], depth: session.stack.length, statePath: session.stack.map((f) => f.state),
  };
  if (session.stack.length === 0) return out;
  out.pending = pendingText(session);
  out.fallback = pendingFallback(session);
  const cur = findState(layout, currentState(session, layout));
  if (cur) {
    const seen = new Set();
    for (const e of cur.edges) {
      if (isPrefix(layout, e.to) || e.output === "") continue;
      if (!seen.has(e.output)) { seen.add(e.output); out.candidates.push(e.output); }
    }
  }
  return out;
}

export function runOps(layout, ops, session = newSession()) {
  let s = session;
  const steps = [];
  for (const op of ops) {
    const r = apply(layout, s, op);
    s = r.session;
    steps.push(r.step);
  }
  return { session: s, steps };
}

// --- validation ------------------------------------------------------------

function tarjanSCC(nodes, successors) {
  const sorted = nodes.slice().sort();
  let index = 0;
  const idx = new Map();
  const low = new Map();
  const onStack = new Set();
  const stack = [];
  const comps = [];
  const strongConnect = (v) => {
    idx.set(v, index); low.set(v, index); index += 1;
    stack.push(v); onStack.add(v);
    for (const w of successors(v)) {
      if (!idx.has(w)) { strongConnect(w); low.set(v, Math.min(low.get(v), low.get(w))); }
      else if (onStack.has(w)) low.set(v, Math.min(low.get(v), idx.get(w)));
    }
    if (low.get(v) === idx.get(v)) {
      const comp = [];
      let w;
      do { w = stack.pop(); onStack.delete(w); comp.push(w); } while (w !== v);
      comp.sort();
      comps.push(comp);
    }
  };
  for (const v of sorted) if (!idx.has(v)) strongConnect(v);
  return comps;
}

export function validate(layout) {
  const problems = [];
  const push = (code, message, extra = {}) => problems.push({ code, severity: "error", message, ...extra });

  if (!layout || layout.schema !== 1) push("schema", "布局 schema 必须为 1");
  const l = layout || { states: [], keys: [], rootState: "" };
  if (!Array.isArray(l.states)) l.states = [];
  if (!Array.isArray(l.keys)) l.keys = [];
  for (const s of l.states) if (!Array.isArray(s.edges)) s.edges = [];
  const stateIds = new Set();
  const keyIds = new Set();
  const stateById = new Map();

  for (const k of l.keys || []) {
    if (!k.id) { push("key-id", "按键缺少 id"); continue; }
    if (keyIds.has(k.id)) push("key-duplicate", "按键 id 重复：" + k.id);
    keyIds.add(k.id);
    if (!k.base) push("key-base", `按键 ${k.id} 的基础层文本为空`);
    if (k.kind && k.kind !== "letter" && k.kind !== "dead") push("key-kind", `按键 ${k.id} 的类型无效：${k.kind}`);
  }

  if (!l.states || l.states.length === 0) push("no-states", "布局没有任何状态");
  for (const s of l.states || []) {
    if (!s.id) { push("state-id", "状态缺少 id"); continue; }
    if (stateIds.has(s.id)) push("state-duplicate", "状态 id 重复：" + s.id);
    stateIds.add(s.id);
    stateById.set(s.id, s);
    if (s.kind !== "root" && s.kind !== "prefix") push("state-kind", `状态 ${s.id} 的类型无效：${s.kind}`);
  }

  if (!l.rootState) push("root-missing", "布局缺少根状态 rootState");
  else {
    const root = stateById.get(l.rootState);
    if (!root) push("root-missing", `根状态 ${l.rootState} 不存在`);
    else if (root.kind !== "root") push("root-kind", `根状态 ${l.rootState} 的类型必须是 root`);
  }
  const roots = (l.states || []).filter((s) => s.kind === "root");
  if (roots.length > 1) push("root-multiple", `布局只能有一个根状态，实际有 ${roots.length} 个`);

  for (const s of l.states || []) {
    if (!s.edges) continue;
    const seen = new Map();
    for (const e of s.edges) {
      if (e.layer !== "base" && e.layer !== "shift") push("edge-layer", `状态 ${s.id} 的边使用了无效层 ${e.layer}`, { stateId: s.id, keyId: e.key, layer: e.layer });
      if (!keyIds.has(e.key)) push("edge-key-unknown", `状态 ${s.id} 的边引用了不存在的按键 ${e.key}`, { stateId: s.id, keyId: e.key });
      if (!e.to) push("edge-target", `状态 ${s.id} 的边缺少目标状态`, { stateId: s.id, keyId: e.key });
      else if (!stateIds.has(e.to)) push("edge-target-unknown", `状态 ${s.id} 的边指向不存在的状态 ${e.to}`, { stateId: s.id, keyId: e.key });
      const ident = e.key + "\u0000" + e.layer;
      if (seen.has(ident)) push("edge-duplicate", `状态 ${s.id} 中按键 ${e.key}（${e.layer} 层）有两条边，拒绝保存`, { stateId: s.id, keyId: e.key, layer: e.layer });
      seen.set(ident, true);
    }
  }

  // Unreachable states from the root.
  if (stateById.has(l.rootState)) {
    const reach = new Set([l.rootState]);
    const queue = [l.rootState];
    while (queue.length) {
      const id = queue.shift();
      const s = stateById.get(id);
      if (!s) continue;
      for (const e of s.edges || []) {
        if (!stateById.has(e.to) || reach.has(e.to)) continue;
        reach.add(e.to);
        queue.push(e.to);
      }
    }
    for (const s of l.states || []) {
      if (s.id && !reach.has(s.id)) push("state-unreachable", `状态 ${s.id} 从根状态不可达`, { stateId: s.id });
    }
  }

  // Prefix-to-prefix cycles with no commit exit. A state has a commit exit when
  // an edge lands on the root state, or its fallback text is non-empty.
  // Prefix-to-prefix edges never commit, whatever text they carry.
  const silent = new Map();
  for (const s of l.states || []) if (s.id && s.kind === "prefix") silent.set(s.id, []);
  const hasExit = new Set();
  for (const s of l.states || []) {
    if (s.kind !== "prefix") continue;
    if (s.fallback) hasExit.add(s.id);
    for (const e of s.edges || []) {
      const target = stateById.get(e.to);
      if (target && target.kind === "root") hasExit.add(s.id);
      if (target && target.kind === "prefix") silent.get(s.id).push(e.to);
    }
  }
  const canExit = new Set();
  let grew = true;
  while (grew) {
    grew = false;
    for (const [id, succ] of silent) {
      if (canExit.has(id)) continue;
      if (hasExit.has(id) || succ.some((t) => canExit.has(t))) { canExit.add(id); grew = true; }
    }
  }
  for (const comp of tarjanSCC(Array.from(silent.keys()), (id) => silent.get(id) || [])) {
    const cyclic = comp.length > 1 || (silent.get(comp[0]) || []).includes(comp[0]);
    if (!cyclic || comp.some((id) => canExit.has(id))) continue;
    push("cycle-no-commit", `前缀状态环没有任何提交出口：${comp.join(" → ")}`, { stateId: comp[0] });
  }

  const ok = problems.every((p) => p.severity !== "error");
  return { ok, problems };
}
