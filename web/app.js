// Layout editor front end. The state table is the source of truth; the on-screen
// keyboard is a generic renderer over the layout's keys. Every interaction
// advances the same finite-state machine in fsm.js (identical to the Go service).

import { BUILTIN_DEMOS } from "./demos.js";
import {
  apply, newSession, preview, validate, normalSession,
  currentState, keyText,
} from "./fsm.js";

const state = {
  layout: null,
  session: newSession(),
  saved: [],
  dirty: false,
  problems: [],
  ok: true,
  serviceUp: false,
};

// ---- tiny DOM helpers ----------------------------------------------------

const $ = (sel, root = document) => root.querySelector(sel);
const $$ = (sel, root = document) => Array.from(root.querySelectorAll(sel));

function el(tag, props = {}, children = []) {
  const node = document.createElement(tag);
  for (const [k, v] of Object.entries(props)) {
    if (k === "class") node.className = v;
    else if (k === "text") node.textContent = v;
    else if (k.startsWith("on")) node.addEventListener(k.slice(2), v);
    else node.setAttribute(k, v);
  }
  for (const c of children) node.append(c);
  return node;
}

function toast(message, kind = "") {
  let node = $(".toast");
  if (!node) {
    node = el("div", { class: "toast" });
    document.body.append(node);
  }
  node.textContent = message;
  node.className = "toast show " + kind;
  clearTimeout(toast._t);
  toast._t = setTimeout(() => node.classList.remove("show"), 2600);
}

const clone = (v) => JSON.parse(JSON.stringify(v));

// ---- service bridge ------------------------------------------------------

async function api(path, options = {}) {
  if (!state.serviceUp) return null;
  try {
    const res = await fetch(path, {
      headers: { "Content-Type": "application/json" },
      ...options,
    });
    const text = await res.text();
    const body = text ? JSON.parse(text) : null;
    return { status: res.status, body };
  } catch (err) {
    state.serviceUp = false;
    return null;
  }
}

async function probeService() {
  try {
    const res = await fetch("/api/health");
    const body = await res.json();
    state.serviceUp = Boolean(body && body.ok);
  } catch (err) {
    state.serviceUp = false;
  }
  if (state.serviceUp) await refreshSaved();
}

async function refreshSaved() {
  const r = await api("/api/layouts");
  if (r && r.body && Array.isArray(r.body.layouts)) {
    state.saved = r.body.layouts;
    renderSaved();
  }
}

// ---- typed-session actions ----------------------------------------------

let mirrorBusy = false;
async function mirror(op) {
  if (!state.serviceUp || mirrorBusy) return;
  mirrorBusy = true;
  const r = await api("/api/preview", {
    method: "POST",
    body: JSON.stringify({ layout: state.layout, session: state.session, op }),
  });
  mirrorBusy = false;
  if (r && r.body && r.body.session) {
    const local = JSON.stringify({ stack: state.session.stack, body: state.session.body });
    const remote = JSON.stringify({ stack: r.body.session.stack, body: r.body.session.body });
    if (local !== remote) {
      // The Go service is authoritative; adopt its session.
      state.session = normalSession(r.body.session);
      renderTyping("已与本地服务同步");
    }
  }
}

function runOp(op) {
  const r = apply(state.layout, state.session, op);
  state.session = r.session;
  return r.step;
}

function press(keyId) {
  let status;
  try {
    const step = runOp({ op: "press", key: keyId });
    if (step.fallback) {
      status = `未匹配：先输出回退 ${JSON.stringify(step.fallback)}，再按根处理`;
    } else if (step.output) {
      status = `提交输出 ${JSON.stringify(step.output)}`;
    } else if (state.session.stack.length) {
      status = `前缀加深到 ${state.session.stack[state.session.stack.length - 1].state}`;
    } else {
      status = `输出 ${JSON.stringify(step.output)}`;
    }
  } catch (err) {
    toast(err.message, "err");
    return;
  }
  renderTyping(status);
  mirror({ op: "press", key: keyId });
}

function backspace() {
  const had = state.session.stack.length;
  runOp({ op: "backspace" });
  renderTyping(had ? `回退一级 → ${currentState(state.session, state.layout)}` : "没有可回退的前缀；已提交正文不受影响");
  mirror({ op: "backspace" });
}

function escapeKey() {
  const had = state.session.stack.length;
  runOp({ op: "escape" });
  renderTyping(had ? "前缀已丢弃" : "没有前缀可丢弃");
  mirror({ op: "escape" });
}

function switchLayer(layer) {
  if (layer !== "base" && layer !== "shift") return;
  const changed = layer !== state.session.layer;
  const had = state.session.stack.length;
  // A real layer change cancels the prefix without printing fallback; picking
  // the already-active layer is a no-op.
  runOp({ op: "switch-layer", layer });
  let status;
  if (!changed) status = `已经在 ${layer} 层`;
  else if (had) status = `切换到 ${layer} 层，前缀已取消（无回退输出）`;
  else status = `切换到 ${layer} 层`;
  renderTyping(status);
  mirror({ op: "switch-layer", layer });
}

function resetSession() {
  state.session = newSession();
  renderTyping("已清空正文与前缀");
}

// ---- rendering: typing surface ------------------------------------------

function renderTyping(status = "") {
  $("#bodyOut").textContent = state.session.body;
  const pv = preview(state.layout, state.session);
  $("#pendingOut").textContent = pv.pending;
  $("#fallbackOut").textContent = pv.pending ? pv.fallback : "";
  const cand = $("#candidatesOut");
  if (cand) {
    cand.textContent = pv.pending
      ? pv.candidates.length
        ? "可提交：" + pv.candidates.map((s) => JSON.stringify(s)).join(" · ")
        : "当前只有「继续前缀」路径"
      : "";
  }
  $("#statusLine").textContent = [
    status,
    `状态 ${currentState(state.session, state.layout)} · ${state.session.layer} 层 · 前缀深度 ${state.session.stack.length}`,
  ].filter(Boolean).join("　·　");
  renderLayerButtons();
  renderKeyboard();
}

function renderLayerButtons() {
  for (const btn of $$(".layer-btn")) {
    btn.classList.toggle("active", btn.dataset.layer === state.session.layer);
  }
}

function renderKeyboard() {
  const kb = $("#keyboard");
  kb.textContent = "";
  renderLayerButtons();
  const layer = state.session.layer;
  const keys = state.layout.keys;

  const rows = [];
  let row = [];
  for (const k of keys) {
    row.push(k);
    if (row.length === 10) { rows.push(row); row = []; }
  }
  if (row.length) rows.push(row);

  for (const r of rows) {
    const rowEl = el("div", { class: "keyboard-row" });
    for (const k of r) {
      const text = keyText(k, layer);
      const isSpace = text === " ";
      const cls = ["key", k.kind === "dead" ? "dead" : "", isSpace ? "wide" : ""].join(" ").trim();
      const btn = el("button", {
        type: "button", class: cls, "data-key": k.id,
        title: `按键 ${k.id} · base ${JSON.stringify(k.base)} · shift ${JSON.stringify(k.shift)}`,
      }, [
        el("span", { class: "cap", text: isSpace ? "空格" : text || k.id }),
        el("span", { class: "sub", text: k.base + (k.shift && k.shift !== k.base ? " / " + k.shift : "") }),
      ]);
      btn.addEventListener("click", () => press(k.id));
      rowEl.append(btn);
    }
    kb.append(rowEl);
  }
  highlightExits();
}

function highlightExits() {
  const cur = state.layout.states.find((s) => s.id === currentState(state.session, state.layout));
  const active = new Set();
  if (cur) for (const e of cur.edges) if (e.layer === state.session.layer) active.add(e.key);
  for (const btn of $$(".key")) {
    btn.style.outline = active.has(btn.dataset.key) ? "2px solid var(--accent)" : "";
  }
}

// ---- rendering: state table ---------------------------------------------

function renderStates() {
  const body = $("#statesBody");
  body.textContent = "";
  const tpl = $("#stateRowTemplate");

  for (const s of state.layout.states) {
    if (!Array.isArray(s.edges)) s.edges = [];
    const frag = tpl.content.cloneNode(true);
    const row = $(".state-row", frag);
    row.dataset.state = s.id;
    $(".state-id", row).textContent = s.id;
    const isRoot = s.id === state.layout.rootState;

    const kindSel = $(".kind-select", row);
    kindSel.value = s.kind;
    kindSel.disabled = isRoot;
    kindSel.addEventListener("change", () => { s.kind = kindSel.value; touch(); });

    const fb = $(".fallback-input", row);
    fb.value = s.fallback || "";
    fb.disabled = s.kind === "root";
    fb.placeholder = s.kind === "root" ? "根状态无回退" : "未匹配普通键先输出此文本";
    fb.addEventListener("input", () => { s.fallback = fb.value; touch(); });

    const del = $(".row-del", row);
    del.disabled = isRoot;
    del.title = isRoot ? "根状态不可删除" : "删除状态（入边改指向根）";
    del.addEventListener("click", () => removeState(s.id));

    renderEdges($(".edges-list", row), s);
    buildEdgeForm($(".edge-form", row), s);
    body.append(frag);
  }
  annotateInbound();
}

function renderEdges(listEl, s) {
  listEl.textContent = "";
  const counts = new Map();
  for (const e of s.edges) {
    const id = e.key + "\u0000" + e.layer;
    counts.set(id, (counts.get(id) || 0) + 1);
  }
  for (const e of s.edges) {
    const dup = counts.get(e.key + "\u0000" + e.layer) > 1;
    const text = el("span", { class: "edge-text" });
    text.append(
      el("span", { text: `${e.key}@${e.layer} → ${e.to}` }),
      el("span", { text: "  " }),
      el("span", { class: "out", text: e.output === "" ? "（继续前缀）" : "= " + JSON.stringify(e.output) }),
    );
    const del = el("button", { type: "button", class: "edge-del", title: "删除出边", text: "✕" });
    del.addEventListener("click", () => {
      const i = s.edges.indexOf(e);
      if (i >= 0) s.edges.splice(i, 1);
      touch();
    });
    listEl.append(el("li", { class: "edge-item" + (dup ? " dup" : "") }, [text, del]));
  }
}

function buildEdgeForm(form, s) {
  const keySel = $(".edge-key", form);
  const toSel = $(".edge-to", form);
  keySel.textContent = "";
  toSel.textContent = "";
  for (const k of state.layout.keys) keySel.append(el("option", { value: k.id, text: `${k.id}（${k.base}）` }));
  for (const t of state.layout.states) toSel.append(el("option", { value: t.id, text: t.id }));
  toSel.value = state.layout.rootState;
  form.onsubmit = (ev) => { ev.preventDefault(); addEdge(s, form); };
}

function addEdge(s, form) {
  const key = $(".edge-key", form).value;
  const layer = $(".edge-layer", form).value;
  const to = $(".edge-to", form).value;
  const output = $(".edge-output", form).value;
  if (!key || !to) { toast("出边需要按键与目标状态", "err"); return; }
  const existing = s.edges.find((e) => e.key === key && e.layer === layer);
  if (existing) {
    toast(`状态 ${s.id} 已存在 ${key}@${layer} 的出边，拒绝添加重复边`, "err");
    return;
  }
  s.edges.push({ key, layer, to, output });
  $(".edge-output", form).value = "";
  touch();
}

function removeState(id) {
  const root = state.layout.rootState;
  if (id === root) return;
  state.layout.states = state.layout.states.filter((s) => s.id !== id);
  for (const s of state.layout.states) {
    for (const e of s.edges) if (e.to === id) e.to = root;
  }
  if (state.session.stack.some((f) => f.state === id)) state.session.stack = [];
  touch();
}

function addPrefixState() {
  const existing = new Set(state.layout.states.map((s) => s.id));
  let n = 1;
  let id = "prefix-" + n;
  while (existing.has(id)) id = "prefix-" + (++n);
  // New states get a fresh, stable id that save/reopen preserves verbatim.
  state.layout.states.push({ id, name: id, kind: "prefix", fallback: "", edges: [] });
  touch();
  renderStates();
}

function annotateInbound() {
  const inbound = new Set([state.layout.rootState]);
  for (const s of state.layout.states) for (const e of s.edges) inbound.add(e.to);
  for (const row of $$(".state-row")) {
    row.classList.toggle("undefined-state", !inbound.has(row.dataset.state));
  }
}

// ---- validation + save ---------------------------------------------------

function revalidate() {
  const v = validate(state.layout);
  state.problems = v.problems;
  state.ok = v.ok;
  renderValidation();
  return v;
}

function renderValidation() {
  const panel = $("#validationPanel");
  panel.textContent = "";
  const errors = state.problems.filter((p) => p.severity === "error");
  const summary = el("div", { class: "validation-summary " + (state.ok ? "ok" : "bad") });
  if (state.problems.length === 0) summary.textContent = "校验通过：可以保存";
  else if (state.ok) summary.textContent = "校验通过（含提示）";
  else summary.textContent = `无法保存：${errors.length} 个错误`;
  panel.append(summary);

  if (state.problems.length) {
    const list = el("ul", { class: "problem-list" });
    for (const p of state.problems) {
      const line = el("li", { class: p.severity === "warning" ? "warn" : "" });
      line.append(
        el("span", { class: "code", text: `[${p.code}] ` }),
        el("span", { text: p.message }),
      );
      list.append(line);
    }
    panel.append(list);
  }
  const save = $("#btnSave");
  save.disabled = !state.ok;
  save.title = state.ok ? "校验并保存到本地 Go 服务" : "存在错误，拒绝保存";
}

function touch() {
  state.dirty = true;
  const badge = $("#saveState");
  badge.textContent = "未保存的修改";
  badge.className = "save-state dirty";
  renderStates();
  revalidate();
  if (!state.layout.states.some((s) => s.id === currentState(state.session, state.layout))) {
    state.session.stack = [];
  }
  renderTyping("");
}

function markSaved() {
  state.dirty = false;
  $("#saveState").textContent = "已保存";
  $("#saveState").className = "save-state saved";
}

async function save() {
  if (!revalidate().ok) { toast("存在校验错误，拒绝保存", "err"); return; }
  if (!state.serviceUp) {
    try {
      localStorage.setItem("layoutlab:" + state.layout.id, JSON.stringify(state.layout));
      toast("本地服务未连接；已存入浏览器 localStorage", "");
      markSaved();
    } catch (err) { toast("保存失败：" + err.message, "err"); }
    return;
  }
  const r = await api("/api/layouts", {
    method: "POST",
    body: JSON.stringify({ layout: state.layout }),
  });
  if (!r) { toast("无法连接本地服务", "err"); return; }
  if (r.status === 201) {
    toast("已保存到本地服务", "ok");
    markSaved();
    await refreshSaved();
  } else if (r.status === 422 && r.body) {
    state.problems = (r.body.validation && r.body.validation.problems) || [];
    state.ok = false;
    renderValidation();
    toast("服务拒绝保存：" + (r.body.error || "校验失败"), "err");
  } else {
    toast("保存失败：" + (r.body && r.body.error ? r.body.error : "HTTP " + r.status), "err");
  }
}

function renderSaved() {
  const sel = $("#savedSelect");
  sel.textContent = "";
  if (!state.saved.length) { sel.append(el("option", { value: "", text: "（无）" })); return; }
  for (const id of state.saved) sel.append(el("option", { value: id, text: id }));
}

async function openSaved() {
  const id = $("#savedSelect").value;
  if (!id) return;
  if (!state.serviceUp) {
    const raw = localStorage.getItem("layoutlab:" + id);
    if (!raw) { toast("本地服务未连接，且 localStorage 无此布局", "err"); return; }
    applyLayout(JSON.parse(raw), "已从 localStorage 打开 " + id);
    return;
  }
  const r = await api("/api/layouts/" + encodeURIComponent(id));
  if (!r || r.status !== 200) { toast("打开失败", "err"); return; }
  applyLayout(r.body.layout, "已从本地服务打开 " + id);
}

// ---- lifecycle -----------------------------------------------------------

function applyLayout(layout, note) {
  state.layout = clone(layout);
  // Go may serialize an empty edge list as null; the table renderer expects arrays.
  for (const s of state.layout.states) if (!Array.isArray(s.edges)) s.edges = [];
  if (!Array.isArray(state.layout.keys)) state.layout.keys = [];
  state.session = newSession();
  $("#layoutId").value = state.layout.id;
  $("#layoutName").value = state.layout.name;
  state.dirty = false;
  $("#saveState").textContent = "已载入";
  $("#saveState").className = "save-state";
  renderStates();
  revalidate();
  renderTyping(note || "已载入布局 " + state.layout.id);
}

async function loadDemo(id) {
  if (!id) return;
  if (state.serviceUp) {
    const r = await api("/api/demos/" + encodeURIComponent(id));
    if (r && r.status === 200) {
      applyLayout(r.body.layout, `已载入内置布局 ${r.body.layout.name}`);
      return;
    }
  }
  const built = BUILTIN_DEMOS[id];
  if (built) applyLayout(built, `已载入内置布局 ${built.name}`);
  else toast("未知内置布局", "err");
}

function populateDemos() {
  const sel = $("#demoSelect");
  sel.textContent = "";
  for (const id of Object.keys(BUILTIN_DEMOS)) {
    sel.append(el("option", { value: id, text: BUILTIN_DEMOS[id].name }));
  }
  sel.value = Object.keys(BUILTIN_DEMOS)[0] || "";
}

function bindChrome() {
  $("#demoSelect").addEventListener("change", (e) => loadDemo(e.target.value));
  $("#loadDemo").addEventListener("click", () => loadDemo($("#demoSelect").value));
  $("#savedSelect").addEventListener("change", (e) => { if (e.target.value) openSaved(); });
  $("#openSaved").addEventListener("click", openSaved);
  $("#btnAddState").addEventListener("click", addPrefixState);
  $("#btnValidate").addEventListener("click", () => {
    revalidate();
    toast(state.ok ? "校验通过" : "存在校验错误", state.ok ? "ok" : "err");
  });
  $("#btnSave").addEventListener("click", save);
  $("#btnBackspace").addEventListener("click", backspace);
  $("#btnEscape").addEventListener("click", escapeKey);
  $("#btnReset").addEventListener("click", resetSession);
  for (const btn of $$(".layer-btn")) btn.addEventListener("click", () => switchLayer(btn.dataset.layer));

  $("#layoutId").addEventListener("input", (e) => {
    state.layout.id = e.target.value.trim();
    state.dirty = true;
    $("#saveState").textContent = "未保存的修改";
  });
  $("#layoutName").addEventListener("input", (e) => {
    state.layout.name = e.target.value;
    state.dirty = true;
    $("#saveState").textContent = "未保存的修改";
  });

  window.addEventListener("keydown", (ev) => {
    if (ev.target && /^(INPUT|SELECT|TEXTAREA)$/.test(ev.target.tagName)) return;
    if (ev.metaKey || ev.ctrlKey || ev.altKey) return;
    if (ev.key === "Escape") { ev.preventDefault(); escapeKey(); return; }
    if (ev.key === "Backspace") { ev.preventDefault(); backspace(); return; }
    if (ev.key === "Shift") { if (state.session.layer !== "shift") switchLayer("shift"); return; }
    const text = ev.key.length === 1 ? ev.key : "";
    if (!text) return;
    const key = state.layout.keys.find((k) => keyText(k, state.session.layer) === text || k.base === text);
    if (key) { ev.preventDefault(); press(key.id); }
  });
}

async function boot() {
  populateDemos();
  bindChrome();
  await probeService();
  await loadDemo($("#demoSelect").value);
}

window.LayoutLab = {
  get layout() { return state.layout; },
  get session() { return state.session; },
  get problems() { return state.problems; },
  press, backspace, escape: escapeKey, switchLayer, resetSession,
  revalidate, save, loadDemo, applyLayout,
  state,
};

boot();
