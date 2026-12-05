// app.js — browser shell for the Go-backed firmware hex trainer.
//
// Architecture: Go is authoritative for the saved bytes (every committed edit
// is POSTed to the local server and atomically persisted to work.bin). The
// browser keeps only a small row cache for virtualized rendering; the pure
// interaction state machine lives in core.js and is shared with test/checks.mjs.

import {
  EditorState,
  ROW_WIDTH,
  MAX_FILE_SIZE,
  HEX_DIGITS,
  asciiGlyph,
  parseOffset,
  formatOffset,
  formatBytes,
  hexKeyToDigit,
  nibbleView,
} from './core.js';

const ROW_H = 26;          // must match --row-h in styles.css
const OVERSCAN = 6;        // extra rows rendered above/below the viewport
const MAX_ROWS_PER_FETCH = 256;

const $ = (id) => document.getElementById(id);

const els = {
  fileInput: $('file-input'),
  btnOpen: $('btn-open'),
  btnSample: $('btn-sample'),
  btnLarge: $('btn-large'),
  landingOpen: $('landing-open'),
  landingSample: $('landing-sample'),
  landingLarge: $('landing-large'),
  landing: $('landing'),
  workspace: $('workspace'),
  modeOverwrite: $('mode-overwrite'),
  modeInsert: $('mode-insert'),
  layoutDual: $('layout-dual'),
  layoutHex: $('layout-hex'),
  layoutAscii: $('layout-ascii'),
  btnDelete: $('btn-delete'),
  btnUndo: $('btn-undo'),
  undoDepth: $('undo-depth'),
  jumpInput: $('jump-input'),
  btnJump: $('btn-jump'),
  btnDownload: $('btn-download'),
  btnClose: $('btn-close'),
  sessionInfo: $('session-info'),
  cursorInfo: $('cursor-info'),
  selectionInfo: $('selection-info'),
  pendingInfo: $('pending-info'),
  pendingText: $('pending-text'),
  saveInfo: $('save-info'),
  toast: $('toast'),
  hexPane: $('hex-pane'),
  asciiPane: $('ascii-pane'),
  hexScroll: $('hex-scroll'),
  asciiScroll: $('ascii-scroll'),
  hexSpacer: $('hex-spacer'),
  asciiSpacer: $('ascii-spacer'),
  hexRows: $('hex-rows'),
  asciiRows: $('ascii-rows'),
};

let session = null;          // session DTO from Go
let state = null;            // EditorState
let mode = 'overwrite';
let layout = 'dual';
let activeView = 'hex';

// rowIndex -> { index, offset, bytes: number[] } (only rendered windows cached)
const rowCache = new Map();
const inflightRanges = new Set();

let uiVersion = 0;
let dataVersion = 0;
const lastWindowKey = { hex: '', ascii: '' };

let drag = false;
let syncingScroll = false;
let renderQueued = false;
let toastTimer = null;
let lastSavedAt = null;

// All mutations go through one serial chain so a fast two-nibble entry and
// later undo never overtake each other.
let mutationChain = Promise.resolve();

// ---------------------------------------------------------------------------
// Small utilities
// ---------------------------------------------------------------------------

function escapeHtml(s) {
  return String(s).replace(/[&<>"']/g, (ch) => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;',
  }[ch]));
}

function toast(message, kind = 'info') {
  els.toast.textContent = message;
  els.toast.className = `toast ${kind === 'error' ? 'error' : kind === 'success' ? 'success' : ''}`;
  els.toast.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { els.toast.hidden = true; }, 3600);
}

async function api(path, options = {}) {
  const res = await fetch(path, {
    headers: { 'Content-Type': 'application/json' },
    ...options,
  });
  const contentType = res.headers.get('content-type') || '';
  const body = contentType.includes('application/json') ? await res.json() : await res.text();
  if (!res.ok) {
    const msg = body && typeof body === 'object' && body.error ? body.error : `HTTP ${res.status}`;
    throw new Error(msg);
  }
  return body;
}

function enqueueMutation(task) {
  const run = mutationChain.then(task);
  mutationChain = run.catch(() => { /* errors are handled inside tasks */ });
  return run;
}

function markSaved() {
  lastSavedAt = new Date();
  els.saveInfo.classList.add('saved');
  els.saveInfo.textContent = `✓ Go 工作副本已原子保存 · ${lastSavedAt.toLocaleTimeString()}`;
}

// ---------------------------------------------------------------------------
// Session lifecycle
// ---------------------------------------------------------------------------

async function uploadFile(file) {
  if (file.size > MAX_FILE_SIZE) {
    toast(`文件 ${formatBytes(file.size)} 超过 16 MiB 上限`, 'error');
    return;
  }
  const url = `/api/sessions?name=${encodeURIComponent(file.name || 'firmware.bin')}`;
  const res = await fetch(url, { method: 'POST', body: file });
  const body = await res.json().catch(() => null);
  if (!res.ok) throw new Error(body?.error || `上传失败 HTTP ${res.status}`);
  await openSession(body);
}

async function loadSample(kind) {
  const dto = await api('/api/sessions/sample', {
    method: 'POST',
    body: JSON.stringify({ kind }),
  });
  await openSession(dto);
}

async function openSession(dto) {
  session = dto;
  state = new EditorState(dto.size);
  state.mode = mode;
  state.undoDepth = dto.undoDepth || 0;
  rowCache.clear();
  inflightRanges.clear();
  lastWindowKey.hex = lastWindowKey.ascii = '';
  lastSavedAt = null;

  els.landing.hidden = true;
  els.workspace.hidden = false;
  applyLayoutButtons();
  updateToolbar();
  updateStatus();
  renderAll();
  // Reset scroll to top for a freshly opened copy.
  els.hexScroll.scrollTop = 0;
  els.asciiScroll.scrollTop = 0;
  toast(`已打开 ${dto.name}（${formatBytes(dto.size)}）；Go 已保存工作副本`, 'success');
}

async function closeSession() {
  const id = session?.id;
  if (id) {
    try { await api(`/api/sessions/${id}`, { method: 'DELETE' }); }
    catch (err) { console.warn('close session failed', err); }
  }
  session = null;
  state = null;
  rowCache.clear();
  els.workspace.hidden = true;
  els.landing.hidden = false;
  els.jumpInput.value = '';
  updateToolbar();
  updateStatus();
}

async function resyncFromServer() {
  if (!session) return;
  try {
    const dto = await api(`/api/sessions/${session.id}`);
    state.setSize(dto.size);
    state.undoDepth = dto.undoDepth || 0;
    rowCache.clear();
    renderAll();
    updateToolbar();
    updateStatus();
  } catch (err) {
    toast('与 Go 工作副本重新同步失败：' + err.message, 'error');
  }
}

// ---------------------------------------------------------------------------
// Toolbar / mode / layout
// ---------------------------------------------------------------------------

function setMode(next) {
  mode = next;
  els.modeOverwrite.classList.toggle('active', mode === 'overwrite');
  els.modeInsert.classList.toggle('active', mode === 'insert');
  els.modeOverwrite.setAttribute('aria-pressed', String(mode === 'overwrite'));
  els.modeInsert.setAttribute('aria-pressed', String(mode === 'insert'));
  if (state) {
    const cancelled = state.pending ? state.cancelPending() : null;
    state.setMode(mode); // also cancels defensively
    if (cancelled) toast('已切换模式，未完成的半字节预览已取消（未写入字节）');
    renderAll();
    updateStatus();
  }
}

function setLayout(next) {
  layout = next;
  els.workspace.classList.remove('layout-dual', 'layout-hex', 'layout-ascii');
  els.workspace.classList.add(`layout-${layout}`);
  applyLayoutButtons();
  if (state) {
    const hadPending = !!state.pending;
    state.cancelPending(); // switching view layout cancels the nibble
    renderAll();
    updateStatus();
    if (hadPending) toast('已切换视图，未完成的半字节预览已取消（未自动补零）');
    // Re-sync scroll geometry after the panes change visibility.
    requestAnimationFrame(() => {
      els.asciiScroll.scrollTop = els.hexScroll.scrollTop;
      renderPanes();
    });
  }
}

function applyLayoutButtons() {
  for (const [btn, name] of [[els.layoutDual, 'dual'], [els.layoutHex, 'hex'], [els.layoutAscii, 'ascii']]) {
    const on = layout === name;
    btn.classList.toggle('active', on);
    btn.setAttribute('aria-pressed', String(on));
  }
}

function setActiveView(view) {
  activeView = view;
  els.hexPane.classList.toggle('active-pane', view === 'hex');
  els.asciiPane.classList.toggle('active-pane', view === 'ascii');
}

function updateToolbar() {
  const has = !!session && !!state;
  els.btnDownload.disabled = !has;
  els.btnClose.disabled = !has;
  els.btnUndo.disabled = !has || state.undoDepth <= 0;
  els.undoDepth.textContent = String(state?.undoDepth ?? 0);
  const sel = state?.selection();
  els.btnDelete.disabled = !has || !sel || sel.start === sel.end;
}

function updateStatus() {
  if (!state || !session) {
    els.sessionInfo.textContent = '未打开文件';
    els.cursorInfo.textContent = '光标 —';
    els.selectionInfo.textContent = '选区 —';
    els.pendingInfo.className = 'status-item pending idle';
    els.pendingText.textContent = '就绪：载入样本或选择文件后开始';
    if (!lastSavedAt) els.saveInfo.textContent = 'Go 工作副本未创建';
    updateToolbar();
    return;
  }
  els.sessionInfo.textContent = `${session.name} · ${formatBytes(state.size)} · ${state.size} 字节`;
  const sel = state.selection();
  els.cursorInfo.textContent = `光标 0x${formatOffset(state.focus)} (${state.focus})`;
  if (sel.start === sel.end) {
    els.selectionInfo.textContent = `选区 折叠 @0x${formatOffset(sel.start)}`;
  } else {
    els.selectionInfo.textContent =
      `选区 [0x${formatOffset(sel.start)} … 0x${formatOffset(sel.end)}) 长度 ${sel.end - sel.start}`;
  }
  if (state.pending) {
    const p = state.pending;
    els.pendingInfo.className = 'status-item pending active';
    els.pendingText.textContent =
      `半字节预览 高位 ${HEX_DIGITS[p.high]} @0x${formatOffset(p.offset)} — 再输入一位才提交；移动光标 / 切视图 / 切模式 / Esc 取消`;
  } else {
    els.pendingInfo.className = 'status-item pending idle';
    els.pendingText.textContent = activeView === 'hex'
      ? '就绪：Hex 视图输入两位十六进制提交一个字节（第一位仅预览）'
      : '就绪：ASCII 视图输入可打印字符直接写入一个字节';
  }
  updateToolbar();
}

// ---------------------------------------------------------------------------
// Virtualized rendering
// ---------------------------------------------------------------------------

// Geometry row count includes a final EOF row when the file length is an exact
// multiple of 16 (or the file is empty), so the caret at size always has a
// clickable/rendered home.
function geometryRowCount() {
  if (!state) return 0;
  const full = Math.ceil(state.size / ROW_WIDTH);
  if (state.size === 0 || state.size % ROW_WIDTH === 0) return full + 1;
  return full;
}

function windowRange(scrollEl) {
  const total = geometryRowCount();
  const viewH = scrollEl.clientHeight || 420;
  const top = scrollEl.scrollTop;
  const first = Math.max(0, Math.floor(top / ROW_H) - OVERSCAN);
  const last = Math.min(total - 1, Math.ceil((top + viewH) / ROW_H) + OVERSCAN);
  return { first, last, total };
}

function cellClasses(offset, view) {
  const sel = state.selection();
  const classes = ['cell', view === 'hex' ? 'byte-cell' : 'char-cell'];
  if (offset >= sel.start && offset < sel.end) classes.push('sel');
  if (sel.start === sel.end && state.focus === offset) classes.push('cur');
  if (state.pending && state.pending.offset === offset) classes.push('pending');
  return classes.join(' ');
}

function renderHexRow(rowIndex) {
  const offset = rowIndex * ROW_WIDTH;
  const row = rowCache.get(rowIndex);
  const isFinalGeometry = rowIndex === geometryRowCount() - 1;
  const serverRowCount = Math.ceil(state.size / ROW_WIDTH);
  // Synthetic EOF row (file length is an exact multiple of 16, or empty):
  // no server bytes, just the end-of-file tail target.
  const syntheticEofRow = rowIndex >= serverRowCount;
  const parts = [`<div class="row hex-row" data-row="${rowIndex}" style="height:${ROW_H}px">`,
    `<span class="offset">${formatOffset(offset)}</span>`];

  const byteCount = row ? row.bytes.length : 0;
  if (!syntheticEofRow) {
    for (let k = 0; k < ROW_WIDTH; k++) {
      const off = offset + k;
      if (row && k < byteCount) {
        const b = row.bytes[k];
        const nv = nibbleView(off, b, state);
        const sel = state.selection();
        const isCur = sel.start === sel.end && state.focus === off;
        const caretNib = state.pending && state.pending.offset === off ? 1 : (isCur ? 0 : -1);
        const hiClass = ['nib', nv.previewSlot === 'hi' ? 'preview' : '', caretNib === 0 ? 'nib-caret' : ''].filter(Boolean).join(' ');
        const loClass = ['nib', nv.caretSlot === 'lo' ? 'nib-caret' : '', caretNib === 1 ? 'nib-caret' : ''].filter(Boolean).join(' ');
        parts.push(
          `<span class="${cellClasses(off, 'hex')}" data-offset="${off}" data-byte-index="${k}">` +
          `<span class="${hiClass}" data-nib="0">${nv.hi}</span>` +
          `<span class="${loClass}" data-nib="1">${nv.lo}</span></span>`);
      } else if (!row && k === 0) {
        // Loading skeleton: still a real clickable cell at the right offset.
        parts.push(`<span class="${cellClasses(off, 'hex')} ph-cell" data-offset="${off}" data-byte-index="${k}">` +
          `<span class="nib" data-nib="0">·</span><span class="nib" data-nib="1">·</span></span>`);
      }
    }
  }
  // EOF tail cell for the final geometry row (partial last row or synthetic).
  // When a first nibble is being previewed at EOF (overwrite-at-end append),
  // render the preview slots inside the tail so the half-nibble is visible.
  if (isFinalGeometry) {
    const tailOffset = state.size;
    const pendingHere = state.pending && state.pending.offset === tailOffset;
    let tailInner = '';
    if (pendingHere) {
      const nv = nibbleView(tailOffset, null, state);
      tailInner = `<span class="nib preview" data-nib="0">${nv.hi}</span>` +
        `<span class="nib nib-caret" data-nib="1" aria-label="等待第二个半字节">?</span>`;
    }
    parts.push(`<span class="${cellClasses(tailOffset, 'hex')} row-tail" data-offset="${tailOffset}" data-tail="1" ` +
      `aria-label="文件末尾 ${tailOffset}">${tailInner}</span>`);
  }
  parts.push('</div>');
  return parts.join('');
}

function renderAsciiRow(rowIndex) {
  const offset = rowIndex * ROW_WIDTH;
  const row = rowCache.get(rowIndex);
  const isFinalGeometry = rowIndex === geometryRowCount() - 1;
  const serverRowCount = Math.ceil(state.size / ROW_WIDTH);
  const syntheticEofRow = rowIndex >= serverRowCount;
  const parts = [`<div class="row ascii-row" data-row="${rowIndex}" style="height:${ROW_H}px">`,
    `<span class="offset">${formatOffset(offset)}</span>`];
  const byteCount = row ? row.bytes.length : 0;
  if (!syntheticEofRow) {
    for (let k = 0; k < ROW_WIDTH; k++) {
      const off = offset + k;
      if (row && k < byteCount) {
        const b = row.bytes[k];
        const glyph = escapeHtml(asciiGlyph(b));
        const nonPrint = b < 0x20 || b > 0x7e;
        parts.push(
          `<span class="${cellClasses(off, 'ascii')}${nonPrint ? ' nonprint' : ''}" ` +
          `data-offset="${off}" data-byte-index="${k}" ` +
          `aria-label="偏移 ${off} 字节 0x${b.toString(16).padStart(2, '0').toUpperCase()}">${glyph}</span>`);
      } else if (!row && k === 0) {
        parts.push(`<span class="${cellClasses(off, 'ascii')} ph-cell" data-offset="${off}" data-byte-index="${k}">·</span>`);
      }
    }
  }
  if (isFinalGeometry) {
    parts.push(`<span class="${cellClasses(state.size, 'ascii')} row-tail" data-offset="${state.size}" data-tail="1" aria-label="文件末尾 ${state.size}"></span>`);
  }
  parts.push('</div>');
  return parts.join('');
}

function renderPane(view) {
  if (!state) return;
  const scrollEl = view === 'hex' ? els.hexScroll : els.asciiScroll;
  const spacer = view === 'hex' ? els.hexSpacer : els.asciiSpacer;
  const rowsEl = view === 'hex' ? els.hexRows : els.asciiRows;

  const { first, last, total } = windowRange(scrollEl);
  spacer.style.height = `${total * ROW_H}px`;

  const key = `${first}:${last}:${uiVersion}:${dataVersion}`;
  if (key === lastWindowKey[view]) return;
  lastWindowKey[view] = key;

  rowsEl.style.transform = `translateY(${first * ROW_H}px)`;
  const builder = view === 'hex' ? renderHexRow : renderAsciiRow;
  const html = [];
  for (let i = first; i <= last; i++) html.push(builder(i));
  rowsEl.innerHTML = html.join('');

  ensureRows(first, last);
}

function renderPanes() {
  renderPane('hex');
  renderPane('ascii');
}

function renderAll() {
  uiVersion++;
  renderPanes();
  updateToolbar();
}

function scheduleRender() {
  if (renderQueued) return;
  renderQueued = true;
  requestAnimationFrame(() => {
    renderQueued = false;
    renderPanes();
  });
}

// Fetch any missing row indices inside the window, merging into the cache.
function ensureRows(first, last) {
  if (!session) return;
  const missing = [];
  for (let i = first; i <= last; i++) if (!rowCache.has(i)) missing.push(i);
  if (missing.length === 0) return;

  // Fetch one contiguous span covering the missing indices (windows are small).
  let start = missing[0];
  let end = missing[missing.length - 1];
  if (end - start + 1 > MAX_ROWS_PER_FETCH) end = start + MAX_ROWS_PER_FETCH - 1;
  const rangeKey = `${start}-${end}`;
  if (inflightRanges.has(rangeKey)) return;
  inflightRanges.add(rangeKey);

  api(`/api/sessions/${session.id}/rows?start=${start}&count=${end - start + 1}`)
    .then((res) => {
      for (const row of res.rows) rowCache.set(row.index, row);
      if (Number.isInteger(res.size) && state && res.size !== state.size) {
        // Server is authoritative (e.g. after a mutation race); reconcile.
        state.setSize(res.size);
      }
      dataVersion++;
      renderPanes();
    })
    .catch((err) => {
      console.warn('rows fetch failed', err);
    })
    .finally(() => inflightRanges.delete(rangeKey));
}

function patchCacheByte(offset, value) {
  const rowIndex = Math.floor(offset / ROW_WIDTH);
  const row = rowCache.get(rowIndex);
  if (row && offset - row.offset < row.bytes.length) {
    row.bytes[offset - row.offset] = value;
    dataVersion++;
  }
}

function clearCacheAndRender() {
  rowCache.clear();
  inflightRanges.clear();
  dataVersion++;
  renderAll();
}

// Keep the caret row visible in both synchronized panes.
function ensureCaretVisible() {
  if (!state) return;
  const row = Math.min(Math.floor(state.focus / ROW_WIDTH), geometryRowCount() - 1);
  const top = row * ROW_H;
  const vh = els.hexScroll.clientHeight || 420;
  let target = els.hexScroll.scrollTop;
  if (top < target + 2) target = Math.max(0, top - 2);
  else if (top + ROW_H > target + vh - 2) target = top + ROW_H - vh + 2;
  els.hexScroll.scrollTop = target;
  els.asciiScroll.scrollTop = target;
}

// ---------------------------------------------------------------------------
// Synchronized scrolling
// ---------------------------------------------------------------------------

function bindScrollSync(source, target) {
  source.addEventListener('scroll', () => {
    scheduleRender();
    if (syncingScroll) return;
    syncingScroll = true;
    target.scrollTop = source.scrollTop;
    requestAnimationFrame(() => { syncingScroll = false; });
  }, { passive: true });
}
bindScrollSync(els.hexScroll, els.asciiScroll);
bindScrollSync(els.asciiScroll, els.hexScroll);

// ---------------------------------------------------------------------------
// Pointer selection in both views (event delegation on persistent row hosts)
// ---------------------------------------------------------------------------

function onCellPointerDown(event, view) {
  if (!state || !session) return;
  const cell = event.target.closest ? event.target.closest('[data-offset]') : null;
  if (!cell) return;
  event.preventDefault();
  setActiveView(view);
  const offset = Number(cell.dataset.offset);
  state.pointerDown(offset, event.shiftKey);
  drag = true;
  renderAll();
  updateStatus();
}

els.hexRows.addEventListener('pointerdown', (e) => onCellPointerDown(e, 'hex'));
els.asciiRows.addEventListener('pointerdown', (e) => onCellPointerDown(e, 'ascii'));
els.hexScroll.addEventListener('pointerdown', () => setActiveView('hex'));
els.asciiScroll.addEventListener('pointerdown', () => setActiveView('ascii'));

window.addEventListener('pointermove', (event) => {
  if (!drag || !state) return;
  const node = document.elementFromPoint(event.clientX, event.clientY);
  const cell = node && node.closest ? node.closest('[data-offset]') : null;
  if (!cell) return;
  state.pointerDrag(Number(cell.dataset.offset));
  scheduleRender();
  updateStatus();
});

window.addEventListener('pointerup', () => {
  if (!drag) return;
  drag = false;
  renderAll();
  updateStatus();
});

// ---------------------------------------------------------------------------
// Keyboard: nibble transaction, ASCII direct entry, navigation, delete, undo
// ---------------------------------------------------------------------------

function handleHexDigit(digit) {
  const result = state.pressHexDigit(digit);
  if (result.type === 'preview') {
    renderAll();
    updateStatus();
    return;
  }
  // Second nibble -> exactly one committed byte operation (never two).
  if (!result.grew) patchCacheByte(result.offset, result.value);
  renderAll();
  updateStatus();
  enqueueCommit(result);
}

function enqueueCommit(action) {
  enqueueMutation(async () => {
    if (!session || !state) return;
    try {
      const res = await api(`/api/sessions/${session.id}/byte`, {
        method: 'POST',
        body: JSON.stringify({
          offset: action.offset,
          value: action.value,
          mode: action.mode,
          selBefore: action.selBefore,
        }),
      });
      state.applyMutationResponse(res);
      state.undoDepth += 1;
      markSaved();
      // Reconcile the rendered window with the authoritative Go copy.
      clearCacheAndRender();
      updateStatus();
    } catch (err) {
      toast('字节提交失败：' + err.message, 'error');
      await resyncFromServer();
    }
  });
}

function enqueueDelete(action) {
  enqueueMutation(async () => {
    if (!session || !state) return;
    try {
      const res = await api(`/api/sessions/${session.id}/delete`, {
        method: 'POST',
        body: JSON.stringify({ start: action.start, end: action.end, selBefore: action.selBefore }),
      });
      state.applyMutationResponse(res); // collapses selection to op.selAfter (start)
      state.undoDepth += 1;
      markSaved();
      clearCacheAndRender();
      updateStatus();
      ensureCaretVisible();
      toast(`已删除 ${action.end - action.start} 字节，选区折叠到 0x${formatOffset(action.start)}`, 'success');
    } catch (err) {
      toast('区间删除失败：' + err.message, 'error');
      await resyncFromServer();
    }
  });
}

function deleteCurrentSelection() {
  if (!state) return;
  const action = state.planDelete();
  if (!action) {
    toast('请先在任一视图拖选或 Shift+点击选择一个区间', 'error');
    return;
  }
  enqueueDelete(action);
}

function deleteAtCaret(key) {
  const sel = state.selection();
  if (sel.start !== sel.end) {
    deleteCurrentSelection();
    return;
  }
  const o = state.focus;
  if (key === 'Backspace' && o > 0) {
    enqueueDelete({ start: o - 1, end: o, selBefore: { start: o, end: o } });
  } else if (key === 'Delete' && o < state.size) {
    enqueueDelete({ start: o, end: o + 1, selBefore: { start: o, end: o } });
  }
}

function undo() {
  if (!state || state.undoDepth <= 0) {
    toast('没有可撤销的操作');
    return;
  }
  enqueueMutation(async () => {
    if (!session) return;
    try {
      const res = await api(`/api/sessions/${session.id}/undo`, { method: 'POST' });
      if (!res.op) {
        state.undoDepth = 0;
        updateToolbar();
        return;
      }
      state.applyUndoResponse(res); // restores bytes and op.selBefore
      markSaved();
      clearCacheAndRender();
      updateStatus();
      ensureCaretVisible();
      const sb = res.op.selBefore;
      toast(`已撤销「${res.op.label || res.op.kind}」，字节与操作前选区 [${sb.start}, ${sb.end}) 已恢复`, 'success');
    } catch (err) {
      toast('撤销失败：' + err.message, 'error');
      await resyncFromServer();
    }
  });
}

function onKeyDown(event) {
  if (!state || !session) return;
  const target = event.target;
  const tag = target && target.tagName ? target.tagName : '';
  if (tag === 'INPUT' || tag === 'TEXTAREA' || tag === 'SELECT' || (target && target.isContentEditable)) {
    return; // let the jump box / future fields handle their own keys
  }

  if (event.metaKey || event.ctrlKey) {
    if (event.key.toLowerCase() === 'z' && !event.shiftKey) {
      event.preventDefault();
      undo();
    }
    return;
  }
  if (event.altKey) return;

  if (event.key === 'Insert') {
    event.preventDefault();
    setMode(mode === 'overwrite' ? 'insert' : 'overwrite');
    return;
  }
  if (event.key === 'Escape') {
    if (state.cancelPending()) {
      renderAll();
      updateStatus();
      toast('已取消未完成的半字节预览（未补零、未写入）');
    }
    return;
  }

  const arrows = {
    ArrowLeft: [-1, 0],
    ArrowRight: [1, 0],
    ArrowUp: [-ROW_WIDTH, 0],
    ArrowDown: [ROW_WIDTH, 0],
  };
  if (arrows[event.key]) {
    event.preventDefault();
    const [delta] = arrows[event.key];
    state.moveBy(delta, event.shiftKey); // move cancels pending nibble
    renderAll();
    updateStatus();
    ensureCaretVisible();
    return;
  }
  if (event.key === 'Home' || event.key === 'End') {
    event.preventDefault();
    state.moveTo(event.key === 'Home' ? 0 : state.size, event.shiftKey);
    renderAll();
    updateStatus();
    ensureCaretVisible();
    return;
  }
  if (event.key === 'Delete' || event.key === 'Backspace') {
    event.preventDefault();
    deleteAtCaret(event.key);
    return;
  }

  const digit = hexKeyToDigit(event.key);
  if (activeView === 'hex' && digit !== null) {
    event.preventDefault();
    handleHexDigit(digit);
    return;
  }
  if (activeView === 'ascii' && event.key.length === 1) {
    const action = state.pressPrintableChar(event.key);
    if (action) {
      event.preventDefault();
      if (!action.grew) patchCacheByte(action.offset, action.value);
      renderAll();
      updateStatus();
      enqueueCommit(action);
    }
  }
}
document.addEventListener('keydown', onKeyDown, true);

// ---------------------------------------------------------------------------
// Toolbar wiring
// ---------------------------------------------------------------------------

els.btnOpen.addEventListener('click', () => els.fileInput.click());
els.landingOpen.addEventListener('click', () => els.fileInput.click());
els.fileInput.addEventListener('change', async (event) => {
  const file = event.target.files && event.target.files[0];
  event.target.value = '';
  if (!file) return;
  try { await uploadFile(file); }
  catch (err) { toast('打开文件失败：' + err.message, 'error'); }
});

els.btnSample.addEventListener('click', () => loadSample('firmware').catch((e) => toast(e.message, 'error')));
els.landingSample.addEventListener('click', () => loadSample('firmware').catch((e) => toast(e.message, 'error')));
els.btnLarge.addEventListener('click', () => loadSample('large').catch((e) => toast(e.message, 'error')));
els.landingLarge.addEventListener('click', () => loadSample('large').catch((e) => toast(e.message, 'error')));

els.modeOverwrite.addEventListener('click', () => setMode('overwrite'));
els.modeInsert.addEventListener('click', () => setMode('insert'));
els.layoutDual.addEventListener('click', () => setLayout('dual'));
els.layoutHex.addEventListener('click', () => setLayout('hex'));
els.layoutAscii.addEventListener('click', () => setLayout('ascii'));

els.btnDelete.addEventListener('click', deleteCurrentSelection);
els.btnUndo.addEventListener('click', undo);

function doJump() {
  if (!state) return;
  const n = parseOffset(els.jumpInput.value, state.size);
  if (n === null) {
    toast(`偏移无效：请输入 0..${state.size.toString(16).toUpperCase()} 之间的十六进制数`, 'error');
    return;
  }
  state.moveTo(n);
  els.jumpInput.blur();
  renderAll();
  updateStatus();
  ensureCaretVisible();
}
els.btnJump.addEventListener('click', doJump);
els.jumpInput.addEventListener('keydown', (e) => { if (e.key === 'Enter') { e.preventDefault(); doJump(); } });

els.btnDownload.addEventListener('click', () => {
  if (!session) return;
  const a = document.createElement('a');
  a.href = `/api/sessions/${session.id}/download`;
  a.download = session.name;
  document.body.appendChild(a);
  a.click();
  a.remove();
  toast('已请求下载 Go 保存的工作副本');
});
els.btnClose.addEventListener('click', () => { closeSession().catch((e) => toast(e.message, 'error')); });

// Expose a tiny read-only inspection handle for the automated browser demo and
// debugging; the checks.mjs suite primarily drives the real core + HTTP API.
window.__HEX_TRAINER__ = Object.freeze({
  get state() { return state; },
  get session() { return session; },
  get activeView() { return activeView; },
  get layout() { return layout; },
  rowDomCount: () => document.querySelectorAll('#hex-rows .row, #ascii-rows .row').length,
  hexRowDomCount: () => document.querySelectorAll('#hex-rows .hex-row').length,
  asciiRowDomCount: () => document.querySelectorAll('#ascii-rows .ascii-row').length,
});

updateToolbar();
updateStatus();
