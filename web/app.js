// DOM shell for the two-view editor. All domain logic lives in core.js and
// session.js so the same rules drive the browser demo and the automated checks.

import * as core from './core.js';
import {
  createSession, derive, editSource, editUnitsFromRight, beginCellsEdit,
  confirmPending, cancelPending, unitTrace, mappingStatus,
} from './session.js';
import { samples } from './samples.js';

const $ = (id) => document.getElementById(id);
const els = {
  docSelect: $('doc-select'), newBtn: $('btn-new'), saveBtn: $('btn-save'),
  saveAsBtn: $('btn-save-as'), loadSample: $('btn-load-sample'), saveStatus: $('save-status'),
  sourceView: $('source-view'), unitSourceInput: $('unit-source-input'), unitReplace: $('btn-unit-replace'),
  unitInspector: $('unit-inspector'), cellsView: $('cells-view'), cellsInput: $('cells-input'),
  cellsReplace: $('btn-cells-replace'), pendingPanel: $('pending-panel'),
  rulesTable: $('rules-table'), ruleWarning: $('rule-warning'),
  ambiguityList: $('ambiguity-list'), choiceList: $('choice-list'),
  statusJson: $('status-json'), toast: $('toast'), demoBanner: $('browser-demo'),
};

const state = {
  session: null,
  docId: '',
  docName: '',
  selected: new Set(),
  anchor: null,
  lastSavedFingerprint: '',
  history: [],
};

// ---------------------------------------------------------------------------
// small helpers

function toast(message, bad = false) {
  els.toast.hidden = false;
  els.toast.className = 'toast' + (bad ? ' bad' : '');
  els.toast.textContent = message;
  clearTimeout(toast._t);
  toast._t = setTimeout(() => { els.toast.hidden = true; }, 3600);
}

function setStatus(message, kind = '') {
  els.saveStatus.textContent = message;
  els.saveStatus.className = 'status' + (kind ? ' ' + kind : '');
}

function fingerprint(session) {
  return JSON.stringify({ rules: session.doc.rules, text: session.doc.text, choices: session.doc.choices });
}

async function api(path, options = {}) {
  const res = await fetch(path, { headers: { 'Content-Type': 'application/json' }, ...options });
  if (!res.ok) {
    let detail = res.statusText;
    try { const body = await res.json(); detail = body.error || detail; } catch { /* not json */ }
    throw new Error(`${res.status} ${detail}`);
  }
  if (res.status === 204) return null;
  return res.json();
}

function describeUnit(u) {
  return u.kind === 'rule' ? `规则 ${u.ruleId}「${u.source}」` : `未编码「${u.source}」`;
}

function canonicalVersion(rules) {
  try {
    return 'local:v1:' + JSON.stringify(
      core.normalizeRules(rules).map((r) => [r.id, r.source, r.cells, r.priority, r.wholeWord]),
    );
  } catch {
    return 'local:invalid';
  }
}

// ---------------------------------------------------------------------------
// rendering

function render() {
  const session = state.session;
  if (!session) return;
  const d = derive(session);
  renderSource(session, d);
  renderUnits(session, d);
  renderRules(session);
  renderAmbiguities(session);
  renderChoices(session);
  renderPending(session);
  renderSelectionInfo(session, d);
  renderStatus(session, d);
}

function renderSource(session, d) {
  // Contenteditable cannot be repainted on every keystroke without destroying
  // the caret. While focused, leave the user's text alone; on blur/adopt the
  // view is cleared and decorated from the model, which is the source of truth.
  if (els.sourceView.matches(':focus')) return;
  els.sourceView.textContent = '';
  for (const u of d.units) {
    const span = document.createElement('span');
    span.className = 'src-seg ' + u.kind;
    span.dataset.start = String(u.start);
    span.dataset.end = String(u.end);
    span.textContent = session.doc.text.slice(u.start, u.end);
    span.title = describeUnit(u) + `  [${u.start},${u.end})`;
    els.sourceView.appendChild(span);
  }
}

function renderUnits(session, d) {
  els.cellsView.textContent = '';
  if (d.units.length === 0) {
    const hint = document.createElement('div');
    hint.className = 'hint';
    hint.textContent = '原文为空，没有触读单元。';
    els.cellsView.appendChild(hint);
    return;
  }
  d.units.forEach((u, index) => {
    const chip = document.createElement('div');
    chip.className = 'cell-unit ' + u.kind;
    if (state.selected.has(index)) chip.classList.add('selected');
    chip.tabIndex = 0;
    chip.dataset.index = String(index);
    chip.setAttribute('role', 'option');
    chip.setAttribute('aria-selected', state.selected.has(index) ? 'true' : 'false');
    chip.title = `${describeUnit(u)}  [${u.start},${u.end})`;
    const glyph = document.createElement('span');
    glyph.className = 'glyph';
    glyph.textContent = u.cells;
    const label = document.createElement('span');
    label.className = 'label';
    label.textContent = u.kind === 'rule' ? u.ruleId : '未编码';
    chip.appendChild(glyph);
    chip.appendChild(label);
    chip.addEventListener('click', (ev) => toggleSelection(index, ev.shiftKey));
    chip.addEventListener('keydown', (ev) => {
      if (ev.key === 'Enter' || ev.key === ' ') { ev.preventDefault(); toggleSelection(index, ev.shiftKey); }
    });
    els.cellsView.appendChild(chip);
  });
}

function renderRules(session) {
  const body = els.rulesTable.querySelector('tbody');
  body.textContent = '';
  for (const r of session.doc.rules) {
    const tr = document.createElement('tr');
    const values = [
      r.id === undefined ? '（自动编号）' : r.id,
      String(r.source ?? ''),
      String(r.cells ?? ''),
      String(r.priority ?? 0),
      r.wholeWord ? '是' : '否',
    ];
    values.forEach((value, i) => {
      const td = document.createElement('td');
      td.textContent = value;
      if (i === 2) td.className = 'cells';
      tr.appendChild(td);
    });
    body.appendChild(tr);
  }
  try {
    core.normalizeRules(session.doc.rules);
    els.ruleWarning.hidden = true;
  } catch (err) {
    els.ruleWarning.hidden = false;
    els.ruleWarning.textContent = `${err.code || '规则错误'}：${err.message}`;
  }
}

function renderAmbiguities(session) {
  els.ambiguityList.textContent = '';
  let byCells;
  try {
    byCells = new Map();
    for (const r of core.normalizeRules(session.doc.rules)) {
      if (!byCells.has(r.cells)) byCells.set(r.cells, new Set());
      byCells.get(r.cells).add(r.source);
    }
  } catch {
    byCells = new Map();
  }
  let count = 0;
  for (const [cells, sources] of byCells) {
    if (sources.size < 2) continue;
    count += 1;
    const li = document.createElement('li');
    const b = document.createElement('b');
    b.textContent = cells;
    li.appendChild(b);
    li.appendChild(document.createTextNode(` → ${[...sources].sort().join(' / ')}`));
    const note = document.createElement('span');
    note.className = 'hint';
    note.textContent = '（同一 cells，多个 source；反译必须让用户确认）';
    li.appendChild(note);
    els.ambiguityList.appendChild(li);
  }
  if (count === 0) {
    const li = document.createElement('li');
    li.className = 'hint';
    li.textContent = '当前规则中没有「同一 cells 对应多个 source」的样例。';
    els.ambiguityList.appendChild(li);
  }
}

function renderChoices(session) {
  els.choiceList.textContent = '';
  const choices = session.doc.choices || [];
  if (choices.length === 0) {
    const li = document.createElement('li');
    li.className = 'hint';
    li.textContent = '尚未记录人工消歧选择。';
    els.choiceList.appendChild(li);
    return;
  }
  for (const c of choices) {
    const li = document.createElement('li');
    const b = document.createElement('b');
    b.textContent = c.cells;
    li.appendChild(b);
    const verb = document.createElement('div');
    verb.textContent = `→ ${c.source}`;
    li.appendChild(verb);
    if (c.candidates && c.candidates.length) {
      const note = document.createElement('span');
      note.className = 'hint';
      note.textContent = `候选：${c.candidates.join(' / ')} · ${c.decidedAt || ''}`;
      li.appendChild(note);
    }
    els.choiceList.appendChild(li);
  }
}

function renderPending(session) {
  const pending = session.pending;
  els.pendingPanel.textContent = '';
  if (!pending) { els.pendingPanel.hidden = true; return; }
  els.pendingPanel.hidden = false;
  const h3 = document.createElement('h3');
  h3.textContent = '需要人工确认，不会自动选择';
  const p = document.createElement('p');
  p.textContent = `${pending.reason}｜cells：${pending.cells}｜当前原文解释：${pending.previousSource || '（无）'}`;
  const buttons = document.createElement('div');
  buttons.className = 'candidate-buttons';
  for (const cand of pending.candidates) {
    const btn = document.createElement('button');
    btn.textContent = `${cand.source}（${cand.ruleIds.length ? '规则 ' + cand.ruleIds.join('+') : '未编码'}）`;
    if (pending.previousSource === cand.source) btn.classList.add('keep');
    btn.addEventListener('click', () => {
      try {
        confirmPending(session, cand.source);
        state.selected.clear();
        state.anchor = null;
        render();
        setStatus('已按人工选择写回原文并记录消歧。', 'ok');
      } catch (err) { handleError(err); }
    });
    buttons.appendChild(btn);
  }
  const cancel = document.createElement('button');
  cancel.textContent = '取消';
  cancel.addEventListener('click', () => { cancelPending(session); render(); });
  buttons.appendChild(cancel);
  els.pendingPanel.appendChild(h3);
  els.pendingPanel.appendChild(p);
  els.pendingPanel.appendChild(buttons);
  if (pending.rejected && pending.rejected.length) {
    const details = document.createElement('div');
    details.className = 'rejected';
    for (const r of pending.rejected.slice(0, 8)) details.appendChild(document.createTextNode(`${r.source}：${r.reason}；`));
    els.pendingPanel.appendChild(details);
  }
}

function renderSelectionInfo(session, d) {
  const selected = [...state.selected].sort((a, b) => a - b);
  els.unitInspector.textContent = '';
  if (selected.length === 0) {
    els.unitInspector.textContent = '尚未选择触读单元。点右侧单元即可追踪它的原文字素区间。';
    return;
  }
  const contiguous = selected.every((v, i) => i === 0 || v === selected[i - 1] + 1);
  const first = d.units[selected[0]];
  const last = d.units[selected[selected.length - 1]];
  const wrap = document.createElement('div');
  const strong = document.createElement('b');
  strong.textContent = contiguous ? `已选 ${selected.length} 个单元` : '选择不连续：只有连续区间才能整段替换';
  wrap.appendChild(strong);
  if (first && last) {
    const slice = session.doc.text.slice(first.start, last.end);
    wrap.appendChild(document.createTextNode(
      `｜原文字符区间 [${first.start},${last.end})「${slice}」｜首个单元 ${describeUnit(first)}｜` +
      (first.kind === 'rule' ? '该单元的 sources 作为一个整体，不能拆开选择' : '未编码单元'),
    ));
  }
  els.unitInspector.appendChild(wrap);
}

function renderStatus(session, d) {
  els.statusJson.textContent = JSON.stringify({
    docId: state.docId || '（未保存）',
    revision: d.revision,
    rulesVersion: canonicalVersion(session.doc.rules),
    text: d.text,
    cells: d.cells,
    units: d.units.map((u) => ({ rule: u.ruleId, source: u.source, cells: u.cells, range: [u.start, u.end] })),
    pendingCells: session.pending ? session.pending.cells : null,
    choices: session.doc.choices.length,
  }, null, 2);
}

// ---------------------------------------------------------------------------
// selection

function toggleSelection(index, shift) {
  if (shift && state.anchor !== null) {
    const lo = Math.min(index, state.anchor);
    const hi = Math.max(index, state.anchor);
    state.selected = new Set();
    for (let i = lo; i <= hi; i += 1) state.selected.add(i);
  } else if (state.selected.size === 1 && state.selected.has(index)) {
    state.selected.clear();
    state.anchor = null;
  } else {
    state.selected = new Set([index]);
    state.anchor = index;
  }
  render();
}

// ---------------------------------------------------------------------------
// left (source) edits

let composing = false;

function applySourceEdit() {
  const session = state.session;
  if (!session) return;
  const newText = els.sourceView.textContent ?? '';
  const oldText = session.doc.text;
  if (newText === oldText) return;
  const change = core.changeRange(oldText, newText);
  try {
    editSource(session, { start: change.start, end: change.beforeEnd }, change.afterText);
    state.selected.clear();
    state.anchor = null;
    render();
    // Re-render after the debounce: the user is still focused, so renderSource
    // skipped the decoration; once editing stops the mapping repaints on blur.
    const event = session.lastEvent || {};
    const lost = event.lostRuleIds || [];
    const changed = event.changedUnits || [];
    let message = '左侧改动已应用，右侧映射已重算。';
    if (lost.length) message = `已重算；整词规则失效：${lost.join(', ')}`;
    else if (changed.length) message = `已重算；映射改变：${changed.map((x) => '#' + x.index).join(', ')}`;
    setStatus(message, lost.length || changed.length ? 'err' : '');
  } catch (err) {
    handleError(err);
    render();
  }
}

els.sourceView.addEventListener('input', () => {
  if (composing) return;
  clearTimeout(applySourceEdit._t);
  applySourceEdit._t = setTimeout(applySourceEdit, 280);
});
els.sourceView.addEventListener('compositionstart', () => { composing = true; });
els.sourceView.addEventListener('compositionend', () => { composing = false; applySourceEdit(); });
els.sourceView.addEventListener('blur', () => {
  // Commit any pending change first, then repaint decorations from the model.
  applySourceEdit();
  render();
});
els.sourceView.addEventListener('keyup', () => renderSelectionInfo(state.session, derive(state.session)));
els.sourceView.addEventListener('mouseup', () => renderSelectionInfo(state.session, derive(state.session)));

function applyUnitSourceReplace() {
  const selected = [...state.selected].sort((a, b) => a - b);
  if (selected.length === 0) return toast('先在右侧选择一个或多个触读单元。', true);
  const contiguous = selected.every((v, i) => i === 0 || v === selected[i - 1] + 1);
  if (!contiguous) return toast('只能替换连续选择的单元。', true);
  const source = els.unitSourceInput.value;
  if (!source) return toast('请输入替换后的原文。', true);
  try {
    editUnitsFromRight(state.session, selected[0], selected[selected.length - 1] + 1, source);
    state.selected.clear();
    state.anchor = null;
    els.unitSourceInput.value = '';
    render();
    setStatus('已按选中单元替换原文（缩写单元整体替换）。', 'ok');
  } catch (err) { handleError(err); }
}

// ---------------------------------------------------------------------------
// right (cells) edits

function applyCellsReplace() {
  const selected = [...state.selected].sort((a, b) => a - b);
  if (selected.length === 0) return toast('先在右侧选择一个或多个完整单元。', true);
  const contiguous = selected.every((v, i) => i === 0 || v === selected[i - 1] + 1);
  if (!contiguous) return toast('只能替换连续选择的单元。', true);
  const cells = els.cellsInput.value;
  if (!cells) return toast('请输入 cells。', true);
  try {
    beginCellsEdit(state.session, selected[0], selected[selected.length - 1] + 1, cells);
    state.selected.clear();
    state.anchor = null;
    els.cellsInput.value = '';
    render();
  } catch (err) { handleError(err); }
}

function handleError(err) {
  if (err instanceof core.DomainError) {
    toast(`${err.code}：${err.message}`, true);
    if (err.code === 'STALE_MAPPING') setStatus('旧映射已过期，不能用于反向写回；右侧已按当前原文重算。', 'err');
  } else {
    toast(String(err && err.message ? err.message : err), true);
  }
}

// ---------------------------------------------------------------------------
// documents

function sampleToSession(id) {
  const s = samples[id];
  return createSession({ id, name: s.name, rules: s.rules, text: s.text, choices: s.choices });
}

function adoptSession(session, docId, docName) {
  state.session = session;
  state.docId = docId || '';
  state.docName = docName || '';
  state.selected.clear();
  state.anchor = null;
  state.lastSavedFingerprint = fingerprint(session);
  els.sourceView.dataset.decorated = '0';
  render();
}

async function refreshDocList() {
  try {
    const list = await api('/api/docs');
    els.docSelect.textContent = '';
    const placeholder = document.createElement('option');
    placeholder.value = '';
    placeholder.textContent = '（已保存文档）';
    els.docSelect.appendChild(placeholder);
    for (const doc of list) {
      const opt = document.createElement('option');
      opt.value = doc.id;
      opt.textContent = `${doc.name || doc.id}（修订 ${doc.revision}）`;
      els.docSelect.appendChild(opt);
    }
    els.docSelect.value = state.docId || '';
    setStatus('已连接本地保存服务。');
  } catch {
    els.docSelect.textContent = '';
    setStatus('未连接保存服务：可用内置示例演示；保存需先启动 go run ./cmd/editor。', 'err');
  }
}

async function loadDoc(id) {
  if (!id) return;
  try {
    const doc = await api('/api/docs/' + encodeURIComponent(id));
    const session = createSession({
      id: doc.id, name: doc.name, rules: doc.rules, text: doc.text,
      choices: doc.choices, rulesVersion: doc.rulesVersion,
    });
    adoptSession(session, doc.id, doc.name || doc.id);
    setStatus(
      `已重新打开「${doc.name || doc.id}」：原文、触读单元与 ${doc.choices.length} 条消歧记录已恢复；` +
      `规则版本 ${doc.rulesVersion || '（未记录）'} 与保存时一致。`,
      'ok',
    );
  } catch (err) {
    handleError(err);
  }
}

async function saveDoc(asNew = false) {
  const session = state.session;
  if (!session) return;
  if (asNew || !state.docId) {
    const proposed = window.prompt('保存文档 ID（字母、数字、-、_）', state.docId || 'demo-1');
    if (!proposed) return;
    state.docId = proposed.trim();
  }
  state.docName = state.docName || state.docId;
  const payload = {
    schema: 1,
    id: state.docId,
    name: state.docName,
    rules: session.doc.rules,
    text: session.doc.text,
    choices: session.doc.choices,
  };
  try {
    const saved = await api('/api/docs/' + encodeURIComponent(state.docId), {
      method: 'PUT', body: JSON.stringify(payload),
    });
    state.lastSavedFingerprint = fingerprint(session);
    setStatus(`已保存「${saved.name || saved.id}」修订 ${saved.revision}。`, 'ok');
    await refreshDocList();
    els.docSelect.value = state.docId;
  } catch (err) {
    handleError(err);
    setStatus('保存失败：' + (err.message || err), 'err');
  }
}

function newDoc() {
  const id = window.prompt('新文档 ID（字母、数字、-、_）', 'lesson-demo');
  if (!id) return;
  state.docId = id.trim();
  state.docName = state.docId;
  adoptSession(createSession({
    id: state.docId, name: state.docName, rules: samples['lesson-basic'].rules, text: 'ab abc ab', choices: [],
  }), state.docId, state.docName);
  setStatus('已新建文档（尚未保存）。');
}

function loadSampleDialog() {
  const names = Object.keys(samples);
  const pick = window.prompt(`载入内置示例：${names.join(' / ')}`, names[0]);
  if (!pick || !samples[pick]) return toast('示例不存在。', true);
  adoptSession(sampleToSession(pick), '', samples[pick].name);
  els.docSelect.value = '';
  setStatus(`已载入示例「${samples[pick].name}」（未保存）。`);
}

// ---------------------------------------------------------------------------
// wiring / boot

els.docSelect.addEventListener('change', () => loadDoc(els.docSelect.value));
els.saveBtn.addEventListener('click', () => saveDoc(false));
els.saveAsBtn.addEventListener('click', () => saveDoc(true));
els.newBtn.addEventListener('click', newDoc);
els.loadSample.addEventListener('click', loadSampleDialog);
els.unitReplace.addEventListener('click', applyUnitSourceReplace);
els.cellsReplace.addEventListener('click', applyCellsReplace);

window.addEventListener('beforeunload', (ev) => {
  if (state.session && fingerprint(state.session) !== state.lastSavedFingerprint) {
    ev.preventDefault();
    ev.returnValue = '';
  }
});

els.demoBanner.textContent = '演示路径：左侧改原文 → 右侧触读单元立即重算；右侧整段替换 cells 时若对应多种原文，必须人工确认，不会自动选第一个。';

// Boot only inside a real browser (the module is also syntax-checked by
// test/dom-smoke.mjs in Node, where no DOM exists).
if (typeof document !== 'undefined' && typeof window !== 'undefined') {
  (async function boot() {
    await refreshDocList();
    adoptSession(sampleToSession('lesson-basic'), '', samples['lesson-basic'].name);
  })();
}
