// app.mjs — native browser editor + result/stepper UI for the borrowing-graph
// checker. Talks to the Go service (/api/analyze, /api/trace, /api/replay);
// the witness verifier and offline stepper use the standalone web/replay.mjs.

import {
  EXAMPLES, OP_META, normalizeDoc, locationIndex, validateDoc, shortHash,
  witnessStatus, assignmentText, SYNTAX_HELP,
} from './editor-core.mjs';
import {
  replayDocument, findMinimalWitness, enumerateAssignments,
  effectiveFlags, parseInstruction,
} from './replay.mjs';
import { fingerprint } from './canonical.mjs';

const $ = (sel, root = document) => root.querySelector(sel);
const $$ = (sel, root = document) => [...root.querySelectorAll(sel)];

function esc(s) {
  return String(s ?? '').replace(/[&<>"']/g, (c) => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;',
  }[c]));
}

function el(tag, className, text) {
  const e = document.createElement(tag);
  if (className) e.className = className;
  if (text !== undefined) e.textContent = text;
  return e;
}

const SAVED_KEY = 'borrowcheck.savedWitnesses.v1';
const CODE_LABELS = {
  NAME_ALREADY_BOUND: '同名绑定冲突',
  NAME_NOT_BOUND: '绑定不存在/已结束',
  END_OWNER_NOT_REF: 'end 了所有者',
  END_HAS_ACTIVE_CHILDREN: '父引用仍有子引用',
  SHARED_READONLY: '共享引用只读',
  FROZEN_BY_CHILD: '独占引用被子引用冻结',
  OWNER_READ_EXCLUSIVE_ROOT: '所有者读遇独占根借用',
  OWNER_WRITE_HAS_BORROWS: '所有者写时仍有借用',
  MOVE_HAS_BORROWS: '有借用时转移所有权',
  MOVE_SOURCE_NOT_OWNER: '移动源不是所有者',
  MOVE_TARGET_BOUND: '移动目标名已绑定',
  EXCLUSIVE_ROOT_CONFLICT_SHARED: '独占根借用排斥共享根借用',
  EXCLUSIVE_ROOT_CONFLICT_OTHER: '独占引用排斥其他根借用',
  MUT_FROM_SHARED: '不能从共享派生独占',
  DOC_PARSE: '语法错误',
};

// ---------------------------------------------------------------------------
// Local (browser-only) analysis fallback, built on the independent replayer.
// Shapes are normalized to the Go Analysis JSON so the same renderers work.
// ---------------------------------------------------------------------------

function conditionString(flags, a) {
  return flags.map((f) => (a[f] ? f : `!${f}`)).join(' and ');
}

function roleFor(node) {
  if (node.kind === 'owner') return '资源所有者（own 建立）';
  if (node.kind === 'shared') return '共享引用（只读，可多个共存）';
  if (node.kind === 'mut') {
    return node.status === 'frozen' ? '独占引用：有活跃子引用，暂时冻结' : '独占引用（排斥其他根借用）';
  }
  return node.kind;
}

// Reconstruct a presentation chain from a replayed step snapshot (fallback path).
export function chainFromSnapshot(step) {
  let anchorName = '';
  try {
    const p = parseInstruction(step.text);
    if (['read', 'write', 'end', 'own'].includes(p.op)) anchorName = p.args[0];
    else if (p.op === 'shared' || p.op === 'mut') {
      anchorName = step.code === 'NAME_ALREADY_BOUND' ? p.args[2] : p.args[0];
    } else if (p.op === 'move') {
      anchorName = step.code === 'MOVE_TARGET_BOUND' ? p.args[2] : p.args[0];
    }
  } catch { /* ignore */ }
  const bs = step.state?.bindings ?? [];
  let anchor = bs.find((b) => b.name === anchorName && b.active) || bs.find((b) => b.name === anchorName);
  if (!anchor && step.focusId) anchor = bs.find((b) => b.id === step.focusId);
  if (!anchor) return [];
  const rev = [];
  const seen = new Set();
  let cur = anchor;
  while (cur && !seen.has(cur.id)) {
    seen.add(cur.id);
    rev.push(cur);
    if (!cur.parentId) break;
    cur = bs.find((b) => b.id === cur.parentId);
  }
  const chain = rev.reverse().map((b) => ({
    name: b.name, kind: b.kind, status: b.status, role: roleFor(b),
    parent: b.parentName || '', bornPath: b.bornPath, bornSeq: b.bornSeq,
  }));
  if (step.code === 'FROZEN_BY_CHILD' || step.code === 'END_HAS_ACTIVE_CHILDREN') {
    for (const b of bs) {
      if (b.parentId === anchor.id && b.active && !seen.has(b.id)) {
        seen.add(b.id);
        chain.push({ name: b.name, kind: b.kind, status: b.status, role: roleFor(b), parent: anchor.name, bornPath: b.bornPath });
      }
    }
  }
  return chain;
}

export function localAnalyze(doc) {
  const d = normalizeDoc(doc);
  const flags = effectiveFlags(d);
  const assigns = enumerateAssignments(flags);
  const map = new Map();
  const order = [];
  const paths = [];
  let clean = 0;
  assigns.forEach((assignment, idx) => {
    const r = replayDocument(d, assignment);
    paths.push({ valuationIndex: idx, assignment: { ...assignment }, diagnostics: r.diagnostics.length });
    if (r.diagnostics.length === 0) clean += 1;
    for (const f of r.diagnostics) {
      if (!map.has(f.path)) {
        const badStep = r.steps.find((s) => s.path === f.path && !s.ok);
        map.set(f.path, {
          id: 'd-' + f.path.replace(/[^A-Za-z0-9]/g, '-'),
          loc: { seq: f.seq, path: f.path, text: f.text, op: f.op, depth: badStep?.depth ?? 0 },
          code: f.code, severity: 'error', message: f.message,
          witness: {
            assignment: { ...assignment }, condition: conditionString(flags, assignment),
            valuationIndex: idx, programHash: null,
          },
          chain: badStep ? chainFromSnapshot(badStep) : [],
          hits: [{ valuationIndex: idx, assignment: { ...assignment }, code: f.code, message: f.message }],
        });
        order.push(f.path);
      } else {
        map.get(f.path).hits.push({ valuationIndex: idx, assignment: { ...assignment }, code: f.code, message: f.message });
      }
    }
  });
  const diagnostics = order.map((k) => map.get(k)).sort((a, b) => a.loc.seq - b.loc.seq);
  return {
    programHash: null, flags, valuations: assigns.length, diagnostics, paths,
    summary: { diagnosticCount: diagnostics.length, valuationsClean: clean, valuationsDirty: assigns.length - clean },
    _local: true,
  };
}

// ---------------------------------------------------------------------------
// Controller
// ---------------------------------------------------------------------------

function boot() {
  const state = {
    doc: normalizeDoc(EXAMPLES.counterexample.doc),
    hash: '',
    analysis: null,
    serverOnline: false,
    trace: null,
    traceIndex: 0,
    traceAssignment: null,
    traceSource: '',
    saved: loadSaved(),
    activeTab: 'diagnostics',
  };

  const treeEl = $('#docTree');
  const flagsRow = $('#flagsRow');
  const examplesRow = $('#examplesRow');
  const diagList = $('#diagList');
  const pathList = $('#pathList');
  const savedList = $('#savedList');
  const graphView = $('#graphView');
  const bindingsView = $('#bindingsView');
  const timelineEl = $('#timeline');
  const stepInfo = $('#stepInfo');

  $('#syntaxPre').textContent = SYNTAX_HELP;

  let toastTimer = null;
  function toast(msg, kind = '') {
    let t = $('.toast');
    if (!t) { t = el('div', 'toast'); document.body.appendChild(t); }
    t.textContent = msg;
    t.className = 'toast show' + (kind ? ' ' + kind : '');
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => { t.className = 'toast'; }, 2600);
  }

  function loadSaved() {
    try { return JSON.parse(localStorage.getItem(SAVED_KEY) || '[]'); }
    catch { return []; }
  }
  function persistSaved() {
    try { localStorage.setItem(SAVED_KEY, JSON.stringify(state.saved)); } catch { /* private mode */ }
    $('#savedCount').textContent = state.saved.length;
  }
  $('#savedCount').textContent = state.saved.length;

  // ---- API ----
  async function api(path, body, timeoutMs = 15000) {
    const ctrl = new AbortController();
    const timer = setTimeout(() => ctrl.abort(), timeoutMs);
    try {
      const res = await fetch(path, {
        method: 'POST', headers: { 'content-type': 'application/json' },
        body: JSON.stringify(body), signal: ctrl.signal,
      });
      const data = await res.json().catch(() => null);
      if (!res.ok || (data && data.error)) {
        const e = new Error(data?.error?.message || `HTTP ${res.status}`);
        e.code = data?.error?.code || 'HTTP_ERROR';
        e.payload = data?.error;
        throw e;
      }
      return data;
    } finally { clearTimeout(timer); }
  }

  async function checkHealth() {
    try {
      const ctrl = new AbortController();
      const t = setTimeout(() => ctrl.abort(), 2500);
      const res = await fetch('/api/health', { signal: ctrl.signal });
      clearTimeout(t);
      if (!res.ok) throw new Error('bad health');
      const h = await res.json();
      state.serverOnline = !!h.ok;
    } catch { state.serverOnline = false; }
    const dot = $('#serviceDot');
    dot.className = 'dot ' + (state.serverOnline ? 'dot-ok' : 'dot-bad');
    $('#serviceText').textContent = state.serverOnline
      ? 'Go 检查服务已连接（/api/analyze）'
      : 'Go 检查服务未连接';
    $('#offlineBanner').classList.toggle('hidden', state.serverOnline);
  }

  // ---- flags editor ----
  function renderFlags() {
    flagsRow.innerHTML = '';
    if (state.doc.flags.length === 0) {
      flagsRow.appendChild(el('span', 'cond-empty', '（未声明 flag；无 if 时只有一条路径）'));
    }
    state.doc.flags.forEach((f, i) => {
      const chip = el('span', 'flag-chip');
      chip.appendChild(el('span', null, f));
      const btn = el('button', null, '×');
      btn.title = `删除 flag ${f}`;
      btn.addEventListener('click', () => {
        state.doc.flags.splice(i, 1);
        renderFlags();
        scheduleAnalyze();
      });
      chip.appendChild(btn);
      flagsRow.appendChild(chip);
    });
  }

  $('#flagAddForm').addEventListener('submit', (e) => {
    e.preventDefault();
    const input = $('#flagInput');
    const name = input.value.trim();
    if (!/^[A-Za-z_][A-Za-z0-9_]*$/.test(name)) return toast('flag 名需为标识符', 'error');
    if (['and', 'or', 'not', 'true', 'false'].includes(name.toLowerCase())) return toast('flag 名不能是条件关键字', 'error');
    if (state.doc.flags.includes(name)) return toast('flag 已存在', 'error');
    if (state.doc.flags.length >= 8) return toast('最多 8 个 flag', 'error');
    state.doc.flags.push(name);
    input.value = '';
    renderFlags();
    scheduleAnalyze();
  });

  // ---- examples ----
  function renderExamples() {
    examplesRow.innerHTML = '';
    for (const [key, ex] of Object.entries(EXAMPLES)) {
      const b = el('button', 'example-btn');
      b.type = 'button';
      b.appendChild(el('span', 'ex-title', ex.title));
      b.appendChild(el('span', 'ex-sub', ex.subtitle));
      b.addEventListener('click', () => loadDoc(ex.doc, `已载入示例：${ex.title}`));
      examplesRow.appendChild(b);
    }
  }

  function loadDoc(doc, msg) {
    state.doc = normalizeDoc(doc);
    state.trace = null;
    renderFlags();
    renderTree();
    updateValidation();
    runAnalysis();
    if (msg) toast(msg, 'ok');
  }

  // ---- tree editor ----
  function opClass(text) {
    try { return parseInstruction(text).op; } catch { return ''; }
  }

  function renderTree() {
    treeEl.innerHTML = '';
    renderList(state.doc.program, [], treeEl);
    updateViolationHighlights();
  }

  function renderList(nodes, pathTokens, container) {
    nodes.forEach((node, i) => {
      const tokens = [...pathTokens, i];
      if (typeof node === 'string') {
        container.appendChild(renderLeafRow(node, nodes, i, tokens));
      } else {
        container.appendChild(renderIfCard(node, nodes, i, tokens));
      }
    });
  }

  function renderLeafRow(text, nodes, index, tokens) {
    const row = el('div', 'instr-row');
    const idx = locationIndex(state.doc);
    const path = tokensToPath(tokens);
    const loc = idx.get(path);
    row.dataset.path = path;
    if (loc) row.appendChild(el('span', 'instr-seq', `#${loc.seq}`));
    const op = opClass(text);
    const meta = OP_META[op];
    if (op) {
      const tag = el('span', 'instr-op', op);
      tag.style.background = meta?.color || '#475569';
      row.appendChild(tag);
    }
    const input = el('input', 'instr-text');
    input.value = text;
    input.spellcheck = false;
    input.setAttribute('aria-label', '指令文本');
    input.addEventListener('input', () => {
      nodes[index] = input.value;
      row.classList.toggle('has-error', !!validateOne(input.value));
      scheduleAnalyze();
    });
    row.appendChild(input);

    const warn = el('span', 'row-warn', '');
    if (validateOne(text)) { warn.textContent = '⚠'; warn.title = validateOne(text); row.classList.add('has-error'); }
    row.appendChild(warn);

    row.appendChild(rowActions(nodes, index, tokens, () => {
      nodes.splice(index, 1);
      renderTree(); runAnalysis();
    }, (dir) => {
      const j = index + dir;
      if (j < 0 || j >= nodes.length) return;
      [nodes[index], nodes[j]] = [nodes[j], nodes[index]];
      renderTree(); runAnalysis();
    }));
    return row;
  }

  function rowActions(nodes, index, tokens, onDelete, onMove) {
    const wrap = el('span', 'row-actions');
    const up = el('button', 'icon-btn', '↑'); up.title = '上移'; up.type = 'button';
    up.addEventListener('click', () => onMove(-1));
    const down = el('button', 'icon-btn', '↓'); down.title = '下移'; down.type = 'button';
    down.addEventListener('click', () => onMove(1));
    const del = el('button', 'icon-btn del', '🗑'); del.title = '删除'; del.type = 'button';
    del.addEventListener('click', onDelete);
    wrap.append(up, down, del);
    return wrap;
  }

  function renderIfCard(node, nodes, index, tokens) {
    const card = el('div', 'if-card');
    card.dataset.path = tokensToPath(tokens);
    const head = el('div', 'if-head');
    head.appendChild(el('span', 'if-tag', 'if'));
    const cond = el('input', 'cond-input');
    cond.value = node.if || '';
    cond.spellcheck = false;
    cond.placeholder = '条件，如 b and not c';
    cond.addEventListener('input', () => { node.if = cond.value; scheduleAnalyze(); });
    head.appendChild(cond);
    head.appendChild(rowActions(nodes, index, tokens, () => {
      nodes.splice(index, 1); renderTree(); runAnalysis();
    }, (dir) => {
      const j = index + dir;
      if (j < 0 || j >= nodes.length) return;
      [nodes[index], nodes[j]] = [nodes[j], nodes[index]];
      renderTree(); runAnalysis();
    }));
    card.appendChild(head);

    const thenBlock = el('div', 'branch-block then');
    thenBlock.appendChild(el('div', 'branch-label', 'then 分支'));
    const thenList = el('div', 'branch-list');
    renderList(node.then || (node.then = []), [...tokens, 'then'], thenList);
    thenBlock.appendChild(thenList);
    thenBlock.appendChild(branchAddForm(node.then, [...tokens, 'then'], renderTree));
    card.appendChild(thenBlock);

    const elseBlock = el('div', 'branch-block else');
    elseBlock.appendChild(el('div', 'branch-label', 'else 分支'));
    const elseList = el('div', 'branch-list');
    renderList(node.else || (node.else = []), [...tokens, 'else'], elseList);
    elseBlock.appendChild(elseList);
    elseBlock.appendChild(branchAddForm(node.else, [...tokens, 'else'], renderTree));
    card.appendChild(elseBlock);
    return card;
  }

  function branchAddForm(list, tokens, rerender) {
    const form = el('form', 'branch-add');
    const input = el('input');
    input.placeholder = '添加分支指令，回车';
    const btn = el('button', 'btn btn-small', '＋');
    btn.type = 'submit';
    form.append(input, btn);
    form.addEventListener('submit', (e) => {
      e.preventDefault();
      const line = input.value.trim();
      if (!line) return;
      if (!validateOne(line)) { list.push(line); input.value = ''; rerender(); scheduleAnalyze(); }
      else toast(validateOne(line), 'error');
    });
    return form;
  }

  // Token sequences are: [topIndex] or [topIndex, 'then'|'else', branchIndex, ...].
  function tokensToPath(tokens) {
    let p = 'program';
    for (const t of tokens) {
      if (typeof t === 'number') p += `[${t}]`;
      else p += `.${t}`;
    }
    return p;
  }

  function validateOne(line) {
    try { parseInstruction(line); return ''; } catch (e) { return e.message; }
  }

  function updateValidation() {
    const v = validateDoc(state.doc);
    const box = $('#editorValidation');
    if (v.errors.length === 0) { box.textContent = `语法检查通过 · ${v.leafCount} 条指令 · ${state.doc.flags.length} 个 flag`; box.style.color = 'var(--good)'; }
    else {
      box.style.color = 'var(--bad)';
      box.textContent = '语法问题：\n' + v.errors.slice(0, 6).map((e) => `· ${e.message}${e.text ? `（${e.text}）` : ''}`).join('\n');
    }
  }

  // Highlight editor rows that correspond to current diagnostics.
  function updateViolationHighlights() {
    $$('.instr-row, .if-card', treeEl).forEach((r) => r.classList.remove('is-violation'));
    for (const d of state.analysis?.diagnostics ?? []) {
      const row = treeEl.querySelector(`[data-path="${CSS.escape(d.loc.path)}"]`);
      if (row) row.classList.add('is-violation');
    }
  }

  // ---- top add forms ----
  $('#topAddForm').addEventListener('submit', (e) => {
    e.preventDefault();
    const input = $('#topInstructionInput');
    const line = input.value.trim();
    if (!line) return;
    const err = validateOne(line);
    if (err) return toast(err, 'error');
    state.doc.program.push(line);
    input.value = '';
    renderTree(); updateValidation(); runAnalysis();
  });
  $('#btnAddTopIf').addEventListener('click', () => {
    state.doc.program.push({ if: state.doc.flags[0] || 'b', then: [], else: [] });
    if (!state.doc.flags.length) { state.doc.flags.push('b'); renderFlags(); }
    renderTree(); updateValidation(); runAnalysis();
    toast('已添加 if 分支（条件可编辑）');
  });

  // ---- import / export / copy ----
  $('#btnExport').addEventListener('click', () => {
    const blob = new Blob([JSON.stringify(state.doc, null, 2)], { type: 'application/json' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url; a.download = 'borrow-program.json'; a.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
    toast('已导出 borrow-program.json', 'ok');
  });
  $('#btnCopyJson').addEventListener('click', async () => {
    const text = JSON.stringify(state.doc, null, 2);
    try { await navigator.clipboard.writeText(text); toast('JSON 已复制', 'ok'); }
    catch {
      const ta = document.createElement('textarea'); ta.value = text; document.body.appendChild(ta);
      ta.select(); document.execCommand('copy'); ta.remove(); toast('JSON 已复制', 'ok');
    }
  });
  $('#btnImport').addEventListener('click', () => $('#fileInput').click());
  $('#fileInput').addEventListener('change', async (e) => {
    const file = e.target.files?.[0];
    if (!file) return;
    try {
      const parsed = JSON.parse(await file.text());
      const doc = Array.isArray(parsed) ? { program: parsed } : parsed;
      if (!Array.isArray(doc.program)) throw new Error('JSON 中缺少 program 数组');
      loadDoc(doc, '已导入程序');
    } catch (err) { toast('导入失败：' + err.message, 'error'); }
    e.target.value = '';
  });
  $('#btnAnalyze').addEventListener('click', () => { clearTimeout(analyzeTimer); runAnalysis(); });

  let analyzeTimer = null;
  function scheduleAnalyze() {
    clearTimeout(analyzeTimer);
    analyzeTimer = setTimeout(runAnalysis, 350);
  }

  // ---- analysis ----
  async function runAnalysis() {
    updateValidation();
    try { state.hash = await fingerprint(state.doc); } catch { state.hash = ''; }
    let res;
    if (state.serverOnline) {
      try {
        res = await api('/api/analyze', { doc: state.doc });
        state.analysis = res;
        state.hash = res.programHash || state.hash;
      } catch (e) {
        if (e.code === 'DOC_INVALID') {
          state.analysis = localAnalyze(state.doc);
          toast('服务端文档校验失败，已切换浏览器本地检查', 'error');
        } else {
          state.serverOnline = false;
          await checkHealth();
          state.analysis = localAnalyze(state.doc);
          toast('分析服务不可用，已使用浏览器内置重放检查', 'error');
        }
      }
    } else {
      state.analysis = localAnalyze(state.doc);
    }
    state.trace = null;
    $('#hashText').textContent = state.hash ? `指纹 ${shortHash(state.hash)}` : '';
    renderDiagnostics();
    renderPaths();
    renderSaved();
    updateViolationHighlights();
    $('#diagCount').textContent = state.analysis.diagnostics.length;
    $('#pathCount').textContent = state.analysis.valuations;
  }

  // ---- tabs ----
  $$('.tab').forEach((tab) => tab.addEventListener('click', () => {
    const name = tab.dataset.tab;
    state.activeTab = name;
    $$('.tab').forEach((t) => t.classList.toggle('active', t === tab));
    $$('.tab-pane').forEach((p) => p.classList.toggle('hidden', p.dataset.pane !== name));
    if (name === 'stepper' && !state.trace) ensureDefaultTrace();
  }));

  // ---- diagnostics pane ----
  function renderDiagnostics() {
    diagList.innerHTML = '';
    const diags = state.analysis?.diagnostics ?? [];
    if (diags.length === 0) {
      const vs = state.analysis?.valuations ?? 1;
      const clean = state.analysis?.summary?.valuationsClean ?? vs;
      const empty = el('div', 'empty-state');
      empty.appendChild(el('span', 'big', '✅'));
      empty.appendChild(el('div', null, `全部 ${vs} 条开关路径均合法（${clean} 条路径无诊断）`));
      empty.appendChild(el('div', null, '对象始终存活；每条访问都满足当前路径下的借用规则。'));
      diagList.appendChild(empty);
      return;
    }
    for (const d of diags) diagList.appendChild(renderDiagCard(d));
  }

  function renderChain(chain) {
    const box = el('div', 'chain-box');
    box.appendChild(el('div', 'chain-title', '借用链（从所有者到违规点及冻结子引用）'));
    if (!chain || chain.length === 0) {
      box.appendChild(el('div', 'cond-empty', '（该位置为名称/语法类问题，无借用链）'));
      return box;
    }
    const wrap = el('div', 'chain');
    for (const n of chain) {
      const node = el('div', `chain-node kind-${n.kind} status-${n.status || n.kind}`);
      node.appendChild(el('span', 'cn-name', n.name));
      const kindLabel = n.kind === 'owner' ? '所有者' : n.kind === 'mut' ? '独占' : '共享';
      node.appendChild(el('span', 'cn-kind', kindLabel));
      node.appendChild(el('span', 'cn-role', n.role || CODE_LABELS[n._code] || ''));
      if (n.bornPath) node.title = `建立位置 ${n.bornPath}${n.bornSeq ? `（叶序 #${n.bornSeq}）` : ''}`;
      wrap.appendChild(node);
    }
    box.appendChild(wrap);
    return box;
  }

  function renderDiagCard(d) {
    const card = el('article', 'diag-card');
    const head = el('div', 'diag-head');
    head.appendChild(el('span', 'code-chip', d.code));
    head.appendChild(el('span', null, CODE_LABELS[d.code] || ''));
    head.appendChild(el('span', 'diag-loc', `#${d.loc.seq || '?'} · ${d.loc.path}`));
    card.appendChild(head);
    card.appendChild(el('div', 'diag-text', d.loc.text));
    card.appendChild(el('div', 'diag-msg', d.message));

    // witness
    const wbox = el('div', 'witness-box');
    const wt = el('div', 'witness-title');
    wt.appendChild(document.createTextNode('最小条件见证（false<true，flagID 排序首个触发赋值）：'));
    if (d.witness.condition) wt.appendChild(el('span', 'cond-chip', d.witness.condition));
    else wt.appendChild(el('span', 'cond-empty', '无开关 · 唯一路径'));
    wt.appendChild(el('span', 'diag-loc', `枚举序号 #${d.witness.valuationIndex}`));
    wbox.appendChild(wt);
    const at = el('div', 'assignment-table');
    for (const f of state.analysis.flags) {
      const v = !!d.witness.assignment[f];
      const cell = el('span', `assign-cell ${v ? 't-true' : 't-false'}`, `${f}=${v ? 'true' : 'false'}`);
      at.appendChild(cell);
    }
    wbox.appendChild(at);
    if (d.witness.programHash) wbox.appendChild(el('div', 'diag-loc', `绑定指纹 ${shortHash(d.witness.programHash)}`));
    card.appendChild(wbox);

    card.appendChild(renderChain(d.chain));

    const actions = el('div', 'diag-actions');
    const stepBtn = el('button', 'btn btn-small btn-primary', '▶ 单步看冻结/恢复');
    stepBtn.addEventListener('click', () => openTraceFor(d));
    const replayBtn = el('button', 'btn btn-small', '🔍 独立重放核对');
    replayBtn.addEventListener('click', () => verifyWitnessClient(d, verdict));
    const saveBtn = el('button', 'btn btn-small', '📌 保存见证');
    saveBtn.addEventListener('click', () => saveWitness(d));
    actions.append(stepBtn, replayBtn, saveBtn);
    card.appendChild(actions);
    const verdict = el('div', 'replay-verdict');
    card.appendChild(verdict);
    return card;
  }

  async function verifyWitnessClient(d, verdict) {
    verdict.className = 'replay-verdict';
    verdict.textContent = '独立重放器 web/replay.mjs 正在重放…';
    await new Promise((r) => setTimeout(r, 10));
    const r = replayDocument(state.doc, d.witness.assignment);
    const hit = r.diagnostics.find((x) => x.path === d.loc.path && x.code === d.code);
    const min = findMinimalWitness(state.doc, d.loc.path, d.code);
    const minMatch = min && JSON.stringify(min.assignment) === JSON.stringify(d.witness.assignment);
    if (hit && minMatch) {
      verdict.className = 'replay-verdict ok';
      verdict.innerHTML = `✅ 独立重放复现 <b>${esc(d.code)}</b> @ <b>${esc(d.loc.path)}</b>（${r.steps.length} 步）；`
        + `独立枚举的最小见证与分析器一致（${esc(assignmentText(d.witness.assignment, state.analysis.flags))}）。`
        + `该重放器是独立解释器，未调用 Go 分析器的传播函数。`;
    } else if (hit) {
      verdict.className = 'replay-verdict fail';
      verdict.textContent = `⚠ 重放复现了违规，但最小性核对不一致：重放器最小赋值 ${JSON.stringify(min?.assignment)} vs 见证 ${JSON.stringify(d.witness.assignment)}`;
    } else {
      verdict.className = 'replay-verdict fail';
      verdict.textContent = `❌ 独立重放在该见证下未复现 ${d.loc.path} 的 ${d.code}；见证可能已过期或程序已修改。`;
    }
  }

  function saveWitness(d) {
    state.saved.unshift({
      uid: `${Date.now()}-${Math.random().toString(36).slice(2, 7)}`,
      savedAt: new Date().toISOString(),
      locPath: d.loc.path, text: d.loc.text, code: d.code,
      condition: d.witness.condition || '',
      assignment: { ...d.witness.assignment },
      programHash: d.witness.programHash || state.hash,
    });
    persistSaved();
    renderSaved();
    toast('见证已保存；编辑程序后它会自动标记失效', 'ok');
  }

  // ---- paths pane ----
  function renderPaths() {
    pathList.innerHTML = '';
    for (const p of state.analysis?.paths ?? []) {
      const row = el('button', 'path-row');
      row.type = 'button';
      if (state.traceAssignment && sameAssignment(state.traceAssignment, p.assignment)) row.classList.add('selected');
      row.appendChild(el('span', 'path-index', `路径 #${p.valuationIndex}`));
      const assign = el('span', 'path-assign');
      for (const f of state.analysis.flags) {
        const v = !!p.assignment[f];
        assign.appendChild(el('span', `assign-cell ${v ? 't-true' : 't-false'}`, `${f}=${v ? 'true' : 'false'}`));
      }
      if (state.analysis.flags.length === 0) assign.appendChild(el('span', 'cond-empty', '无开关'));
      row.appendChild(assign);
      const res = el('span', `path-result ${p.diagnostics ? 'dirty' : 'clean'}`, p.diagnostics ? `诊断 ${p.diagnostics} 条` : '全部合法');
      row.appendChild(res);
      row.addEventListener('click', () => {
        switchTab('stepper');
        openTrace(p.assignment, null);
      });
      pathList.appendChild(row);
    }
  }

  function sameAssignment(a, b) {
    const keys = new Set([...Object.keys(a || {}), ...Object.keys(b || {})]);
    return [...keys].every((k) => !!a?.[k] === !!b?.[k]);
  }

  function switchTab(name) {
    state.activeTab = name;
    $$('.tab').forEach((t) => t.classList.toggle('active', t.dataset.tab === name));
    $$('.tab-pane').forEach((p) => p.classList.toggle('hidden', p.dataset.pane !== name));
  }

  // ---- saved witnesses pane ----
  function renderSaved() {
    savedList.innerHTML = '';
    if (state.saved.length === 0) {
      const empty = el('div', 'empty-state');
      empty.appendChild(el('span', 'big', '📌'));
      empty.appendChild(el('div', null, '还没有保存的见证。在诊断卡片上点「保存见证」。'));
      empty.appendChild(el('div', null, '保存后编辑指令，旧见证会被指纹校验判定为失效。'));
      savedList.appendChild(empty);
      return;
    }
    for (const rec of state.saved) savedList.appendChild(renderSavedCard(rec));
  }

  function renderSavedCard(rec) {
    const status = witnessStatus(rec, state.hash);
    const card = el('article', `saved-card ${status === 'stale' ? 'stale' : 'current'}`);
    const head = el('div', 'saved-head');
    head.appendChild(el('span', 'code-chip', rec.code));
    head.appendChild(el('span', 'diag-text', rec.text));
    head.appendChild(el('span', 'diag-loc', rec.locPath));
    card.appendChild(head);
    const wbox = el('div', 'witness-box');
    wbox.appendChild(el('div', 'witness-title', rec.condition ? `条件：${rec.condition}` : '无开关 · 唯一路径'));
    const at = el('div', 'assignment-table');
    for (const [f, v] of Object.entries(rec.assignment)) {
      at.appendChild(el('span', `assign-cell ${v ? 't-true' : 't-false'}`, `${f}=${v ? 'true' : 'false'}`));
    }
    wbox.appendChild(at);
    wbox.appendChild(el('div', 'diag-loc', `见证指纹 ${shortHash(rec.programHash)}`));
    card.appendChild(wbox);

    if (status === 'stale') {
      card.appendChild(el('div', 'stale-banner',
        `⛔ 旧见证已失效：它绑定的程序指纹是 ${shortHash(rec.programHash)}，当前程序指纹是 ${shortHash(state.hash)}。编辑后的新指令不能再作用于该见证；服务端重放会返回 STALE_WITNESS。`));
      const actions = el('div', 'saved-actions');
      const del = el('button', 'btn btn-small btn-danger-ghost', '删除旧见证');
      del.addEventListener('click', () => {
        state.saved = state.saved.filter((x) => x.uid !== rec.uid);
        persistSaved(); renderSaved();
      });
      actions.appendChild(del);
      card.appendChild(actions);
    } else {
      const verdict = el('div', 'replay-verdict');
      const actions = el('div', 'saved-actions');
      const stepBtn = el('button', 'btn btn-small btn-primary', '▶ 单步查看');
      stepBtn.addEventListener('click', () => { switchTab('stepper'); openTrace(rec.assignment, rec.locPath); });
      const replayBtn = el('button', 'btn btn-small', '🔍 独立重放');
      replayBtn.addEventListener('click', () => {
        verdict.className = 'replay-verdict';
        const r = replayDocument(state.doc, rec.assignment);
        const hit = r.diagnostics.find((x) => x.path === rec.locPath && x.code === rec.code);
        if (hit) {
          verdict.className = 'replay-verdict ok';
          verdict.textContent = `✅ 独立重放复现 ${rec.code} @ ${rec.locPath}`;
        } else {
          verdict.className = 'replay-verdict fail';
          verdict.textContent = `❌ 当前程序下该见证不再复现 ${rec.code}`;
        }
      });
      const del = el('button', 'btn btn-small btn-danger-ghost', '删除');
      del.addEventListener('click', () => {
        state.saved = state.saved.filter((x) => x.uid !== rec.uid);
        persistSaved(); renderSaved();
      });
      actions.append(stepBtn, replayBtn, del);
      card.appendChild(actions);
      card.appendChild(verdict);
    }
    return card;
  }

  // ---- stepper ----
  async function ensureDefaultTrace() {
    if (state.trace) return;
    const d = state.analysis?.diagnostics?.[0];
    const assignment = d ? d.witness.assignment : {};
    await openTrace(assignment, d ? d.loc.path : null);
  }

  async function openTrace(assignment, targetPath) {
    state.traceAssignment = assignment || {};
    let trace;
    try {
      trace = await api('/api/trace', { doc: state.doc, assignment: state.traceAssignment });
      state.traceSource = 'go';
    } catch {
      const r = replayDocument(state.doc, state.traceAssignment);
      trace = { steps: r.steps, assignment: r.assignment };
      state.traceSource = 'browser';
    }
    state.trace = trace;
    if (targetPath) {
      const idx = trace.steps.findIndex((s) => s.path === targetPath && !s.ok);
      state.traceIndex = idx >= 0 ? idx : Math.max(0, trace.steps.findIndex((s) => !s.ok));
    } else {
      state.traceIndex = 0;
    }
    renderPaths();
    renderStep();
  }

  $('#stepReset').addEventListener('click', () => { state.traceIndex = 0; renderStep(); });
  $('#stepPrev').addEventListener('click', () => { if (state.traceIndex > 0) { state.traceIndex--; renderStep(); } });
  $('#stepNext').addEventListener('click', () => {
    if (state.trace && state.traceIndex < state.trace.steps.length - 1) { state.traceIndex++; renderStep(); }
  });
  $('#stepViolation').addEventListener('click', () => {
    if (!state.trace) return;
    const idx = state.trace.steps.findIndex((s) => !s.ok);
    if (idx >= 0) { state.traceIndex = idx; renderStep(); }
    else toast('该路径没有违规步骤', 'ok');
  });

  function renderStep() {
    const steps = state.trace?.steps ?? [];
    $('#stepCounter').textContent = steps.length ? `步骤 ${state.traceIndex + 1} / ${steps.length}` : '无步骤';
    $('#stepSource').textContent = state.traceSource === 'go' ? '轨迹来自 Go 检查服务' : '轨迹来自浏览器独立重放器';
    const step = steps[state.traceIndex];
    stepInfo.innerHTML = '';
    graphView.innerHTML = '';
    bindingsView.innerHTML = '';
    timelineEl.innerHTML = '';
    if (!step) { stepInfo.appendChild(el('div', 'cond-empty', '选择一条开关路径开始单步。')); return; }

    // info card
    stepInfo.className = 'step-info ' + (step.ok ? 'good' : 'bad');
    const title = el('div', 'step-title');
    title.appendChild(el('span', 'step-text', step.text || `if ${step.cond || ''}`));
    title.appendChild(el('span', `step-badge ${step.ok ? 'ok' : 'fail'}`, step.ok ? '合法' : '违规'));
    if (step.code) title.appendChild(el('span', 'code-chip', step.code));
    if (step.taken) title.appendChild(el('span', 'cond-chip', `if=${step.cond} → ${step.taken}`));
    stepInfo.appendChild(title);
    if (step.note) stepInfo.appendChild(el('div', 'step-note', step.note));
    if (step.message) stepInfo.appendChild(el('div', 'step-msg', step.message));

    renderGraph(step);
    renderBindingsTable(step);
    renderTimeline(steps);
  }

  function renderGraph(step) {
    const bindings = step.state?.bindings ?? [];
    const childrenMap = new Map();
    for (const b of bindings) {
      if (!childrenMap.has(b.parentId)) childrenMap.set(b.parentId, []);
      childrenMap.get(b.parentId).push(b);
    }
    const forest = el('div', 'graph-forest');
    const roots = bindings.filter((b) => !b.parentId);
    if (roots.length === 0) forest.appendChild(el('div', 'cond-empty', '（当前状态无绑定）'));
    for (const r of roots) forest.appendChild(renderGraphNode(r, childrenMap, step));
    graphView.appendChild(forest);

    const legend = el('div', 'graph-legend');
    for (const [cls, label, color] of [
      ['kind-owner', '所有者', 'var(--good)'], ['kind-shared', '共享引用', 'var(--blue)'],
      ['kind-mut', '独占引用', 'var(--warn)'], ['status-frozen', '冻结中', '#f59e0b'],
      ['status-ended', '已结束', '#94a3b8'],
    ]) {
      const item = el('span');
      const dot = el('span', 'legend-dot'); dot.style.background = color;
      item.append(dot, document.createTextNode(label));
      legend.appendChild(item);
    }
    graphView.appendChild(legend);
  }

  function renderGraphNode(b, childrenMap, step) {
    const tree = el('div', 'g-tree');
    const node = el('div', `g-node kind-${b.kind} status-${b.status}`);
    if (step.focusId && b.id === step.focusId) node.classList.add('focus');
    const nameLine = el('div');
    nameLine.appendChild(el('span', 'g-name', b.name));
    if (b.status === 'frozen') nameLine.appendChild(el('span', 'g-badge frozen', '❄ 冻结'));
    if (b.status === 'ended') nameLine.appendChild(el('span', 'g-badge ended', '已结束'));
    if (b.status === 'moved') nameLine.appendChild(el('span', 'g-badge ended', '已转出'));
    node.appendChild(nameLine);
    node.appendChild(el('div', 'g-meta',
      `${b.kind === 'owner' ? 'owner' : b.kind === 'mut' ? 'mut' : 'shared'}${b.childNames?.length ? ` · 子引用 ${b.childNames.join(', ')}` : ''}`));
    if (b.bornPath) node.title = `诞生于 ${b.bornPath}`;
    tree.appendChild(node);
    const kids = (childrenMap.get(b.id) || []).filter((c) => c.id !== b.id);
    if (kids.length) {
      const cc = el('div', 'g-children');
      for (const k of kids) cc.appendChild(renderGraphNode(k, childrenMap, step));
      tree.appendChild(cc);
    }
    return tree;
  }

  function renderBindingsTable(step) {
    const bindings = step.state?.bindings ?? [];
    if (!bindings.length) { bindingsView.innerHTML = '<div class="cond-empty">当前无绑定。</div>'; return; }
    const table = el('table', 'bindings-table');
    const thead = el('thead');
    const hr = el('tr');
    for (const h of ['名称', '类型', '状态', '父绑定', '诞生位置']) hr.appendChild(el('th', null, h));
    thead.appendChild(hr); table.appendChild(thead);
    const tb = el('tbody');
    for (const b of bindings) {
      const tr = el('tr');
      tr.appendChild(el('td', null, b.name));
      tr.appendChild(el('td', null, b.kind));
      const tdStatus = el('td');
      tdStatus.appendChild(el('span', `status-tag ${b.status}`, b.status));
      tr.appendChild(tdStatus);
      tr.appendChild(el('td', null, b.parentName || (b.kind === 'owner' ? '—（根）' : '')));
      tr.appendChild(el('td', null, b.bornPath || ''));
      tb.appendChild(tr);
    }
    table.appendChild(tb);
    bindingsView.appendChild(table);
  }

  function renderTimeline(steps) {
    steps.forEach((s, i) => {
      const item = el('button', `tl-item ${i === state.traceIndex ? 'current' : ''} ${s.ok ? '' : 'failed'}`);
      item.type = 'button';
      item.appendChild(el('span', 'tl-no', `${i + 1}`));
      item.appendChild(el('span', 'tl-event', s.event || s.op || 'step'));
      const label = s.text || `if ${s.cond || ''}`;
      item.appendChild(el('span', null, label.length > 46 ? label.slice(0, 46) + '…' : label));
      for (const t of s.transitions || []) {
        const resumed = t.from === 'frozen' && t.to === 'mut';
        item.appendChild(el('span', `tl-trans ${resumed ? 'resume' : ''}`, resumed ? `✓${t.name}恢复` : `❄${t.name}冻结`));
      }
      item.addEventListener('click', () => { state.traceIndex = i; renderStep(); });
      timelineEl.appendChild(item);
    });
    const cur = timelineEl.querySelector('.tl-item.current');
    if (cur) cur.scrollIntoView({ block: 'nearest' });
  }

  // ---- diag action entry ----
  async function openTraceFor(d) {
    switchTab('stepper');
    await openTrace(d.witness.assignment, d.loc.path);
  }

  // ---- boot ----
  renderFlags();
  renderExamples();
  renderTree();
  updateValidation();
  persistSaved();
  checkHealth().then(runAnalysis);
}

if (typeof document !== 'undefined') {
  boot();
}

export { boot };
