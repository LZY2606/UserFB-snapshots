/*
 * Fingrid browser layer — plain JavaScript.
 *
 * Responsibilities: selection (single cell + keyboard navigation), the
 * formula bar, inline editing, drag-to-move, and rendering the state the Go
 * engine returns. All workbook ownership and calculation lives in Go; this
 * file never computes cell values and never decides array overlap.
 */

(() => {
  'use strict';

  const COLS = 32;
  const ROWS = 40;

  const state = {
    grid: {},          // "A1" -> {text, kind, source, blocker, reason, raw}
    arrays: [],
    canUndo: false,
    canRedo: false,
    undoHint: '',
    selected: 'A1',
    editing: false,
    moveFrom: null,
    queue: Promise.resolve(),
  };

  const el = {};
  let cellNodes = [];

  // ---------- coordinates ----------

  function colLetter(col) {
    let s = '';
    while (col > 0) {
      col -= 1;
      s = String.fromCharCode(65 + (col % 26)) + s;
      col = Math.floor(col / 26);
    }
    return s;
  }

  function parseAddr(addr) {
    const m = /^([A-Za-z]+)(\d+)$/.exec(addr);
    if (!m) return null;
    let col = 0;
    for (const ch of m[1].toUpperCase()) col = col * 26 + (ch.charCodeAt(0) - 64);
    const row = Number(m[2]);
    if (col < 1 || col > COLS || row < 1 || row > ROWS) return null;
    return {row, col};
  }

  function addrOf(row, col) {
    return colLetter(col) + row;
  }

  function moveAddr(addr, dr, dc) {
    const c = parseAddr(addr);
    if (!c) return addr;
    const row = Math.min(ROWS, Math.max(1, c.row + dr));
    const col = Math.min(COLS, Math.max(1, c.col + dc));
    return addrOf(row, col);
  }

  // ---------- server ----------

  async function post(body) {
    const res = await fetch('/api/action', {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify(body),
    });
    if (!res.ok) throw new Error('HTTP ' + res.status);
    return res.json();
  }

  function applyState(view, message) {
    if (!view) return;
    state.grid = view.cells || {};
    state.arrays = view.arrays || [];
    state.canUndo = !!view.canUndo;
    state.canRedo = !!view.canRedo;
    state.undoHint = view.undoHint || '';
    el.undo.disabled = !state.canUndo;
    el.redo.disabled = !state.canRedo;
    if (message) setMessage(message);
    renderAll();
  }
  async function loadState() {
    try {
      const res = await fetch('/api/state', {cache: 'no-store'});
      const view = await res.json();
      applyState(view, '');
    } catch (err) {
      setMessage('无法连接 Go 引擎：' + err.message);
    }
  }

  async function act(body) {
    // Mutations are serialized: the Go server applies one action at a time,
    // and the UI must not drop a keystroke that arrives during another
    // request. Each action waits for the previous one to settle.
    const run = async () => {
      try {
        const out = await post(body);
        applyState(out.state, out.ok ? '' : (out.message || '操作被拒绝'));
        if (out.ok) {
          setMessage('');
          if (out.label) flashHint(out.label);
        }
        return out;
      } catch (err) {
        setMessage('请求失败：' + err.message);
        return null;
      }
    };
    state.queue = state.queue.then(run, run);
    return state.queue;
  }

  // ---------- rendering ----------

  function buildGrid() {
    el.colHeads.innerHTML = '';
    el.rowHeads.innerHTML = '';
    for (let c = 1; c <= COLS; c++) {
      const name = colLetter(c);
      const head = document.createElement('div');
      head.className = 'col-head';
      head.textContent = name;
      el.colHeads.appendChild(head);
    }
    const rowHeads = [];
    for (let r = 1; r <= ROWS; r++) {
      const head = document.createElement('div');
      head.className = 'row-head';
      head.textContent = String(r);
      el.rowHeads.appendChild(head);
      rowHeads.push(head);
    }
    el.grid.style.setProperty('--cols', String(COLS));
    el.grid.innerHTML = '';
    cellNodes = [];
    for (let r = 1; r <= ROWS; r++) {
      const rowCells = [];
      for (let c = 1; c <= COLS; c++) {
        const cell = document.createElement('div');
        cell.className = 'cell empty';
        cell.dataset.addr = addrOf(r, c);
        cell.dataset.row = String(r);
        cell.dataset.col = String(c);
        cell.setAttribute('role', 'gridcell');
        cell.setAttribute('aria-label', addrOf(r, c));
        el.grid.appendChild(cell);
        rowCells.push(cell);
      }
      cellNodes.push(rowCells);
    }
  }

  function cellAt(addr) {
    const p = parseAddr(addr);
    if (!p) return null;
    return cellNodes[p.row - 1][p.col - 1];
  }

  function renderAll() {
    for (let r = 0; r < ROWS; r++) {
      for (let c = 0; c < COLS; c++) {
        renderCell(cellNodes[r][c]);
      }
    }
    renderSelection();
    syncFormulaBar();
  }

  function renderCell(node) {
    const addr = node.dataset.addr;
    const info = state.grid[addr];
    node.className = 'cell';
    node.removeAttribute('title');
    if (!info) {
      node.classList.add('empty');
      node.textContent = '';
      return;
    }
    node.classList.add(info.kind || 'number');
    node.textContent = info.text != null ? info.text : '';
    if (info.kind === 'blocked') {
      node.title = (info.reason || '被占用') + '：' + addr + ' 被 ' + (info.blocker || '?') + ' 占用';
    } else if (info.kind === 'result' && info.source) {
      node.title = '数组结果格，源格 ' + info.source;
    } else if (info.kind === 'source' && info.raw) {
      node.title = info.raw;
    } else if (info.raw && info.kind === 'formula') {
      node.title = info.raw;
    }
  }

  function renderSelection() {
    for (const row of cellNodes) {
      for (const node of row) node.classList.remove('selected', 'anchor', 'rect-outline');
    }
    const sel = cellAt(state.selected);
    if (sel) sel.classList.add('selected');
    // Outline the published rectangle of the selected array (source or result).
    let anchor = null;
    const info = state.grid[state.selected];
    if (info && info.kind === 'source') anchor = state.selected;
    else if (info && info.kind === 'result' && info.source) anchor = info.source;
    if (anchor) {
      const arr = state.arrays.find(a => a.anchor && addrOf(a.anchor.r, a.anchor.c) === anchor);
      if (arr && arr.live) {
        for (let r = arr.r1; r <= arr.r2; r++) {
          for (let c = arr.c1; c <= arr.c2; c++) {
            const node = cellAt(addrOf(r, c));
            if (node) node.classList.add(r === arr.r1 && c === arr.c1 ? 'anchor' : 'rect-outline');
          }
        }
      }
    }
  }

  function kindLabel(info) {
    if (!info) return '空';
    switch (info.kind) {
      case 'source': return '数组源格';
      case 'result': return '数组结果格';
      case 'blocked': return '被阻挡';
      case 'text': return '手写值';
      case 'formula': return '公式';
      case 'error': return '错误';
      default: return '值';
    }
  }

  function syncFormulaBar() {
    el.addr.textContent = state.selected;
    const info = state.grid[state.selected];
    let raw = '';
    if (info) {
      if (info.kind === 'text') raw = info.text;
      else if (info.raw) raw = info.raw;
      else if (info.kind === 'formula') raw = '=' + info.text;
    }
    el.input.value = raw;
    el.badge.textContent = kindLabel(info);
    el.badge.className = 'badge ' + (info ? info.kind : 'empty');
    // Result cells are read-only in the formula bar: typing there is
    // redirected to the owning source (see startEditing / onInputKeydown).
    const isResult = !!(info && info.kind === 'result');
    el.input.readOnly = isResult;
    el.input.title = isResult ? '数组结果格不可直接编辑，源格是 ' + info.source : '';
  }

  // ---------- messaging ----------

  let hintTimer = null;
  function setMessage(msg) {
    el.message.textContent = msg || '';
  }
  function flashHint(msg) {
    el.hint.textContent = msg;
    clearTimeout(hintTimer);
    hintTimer = setTimeout(() => {
      el.hint.textContent = defaultHint;
    }, 3200);
  }
  let defaultHint = '';

  // ---------- selection & editing ----------

  function select(addr, focusGrid = false) {
    if (!parseAddr(addr)) return;
    state.selected = addr;
    renderSelection();
    syncFormulaBar();
    if (focusGrid) el.grid.focus({preventScroll: true});
    // Keep the selected cell in view.
    const node = cellAt(addr);
    if (node && focusGrid === false) {
      const wrap = el.sheetWrap;
      const r = node.getBoundingClientRect();
      const w = wrap.getBoundingClientRect();
      if (r.bottom > w.bottom) wrap.scrollTop += r.bottom - w.bottom + 8;
      if (r.top < w.top) wrap.scrollTop -= w.top - r.top + 8;
      if (r.right > w.right) wrap.scrollLeft += r.right - w.right + 8;
      if (r.left < w.left) wrap.scrollLeft -= w.left - r.left + 8;
    }
  }

  function editorRect(node) {
    const r = node.getBoundingClientRect();
    return {left: r.left, top: r.top, width: Math.max(r.width, 92), height: Math.max(r.height, 30)};
  }

  function startEditing(initial) {
    if (state.editing) return;
    const info = state.grid[state.selected];
    if (info && info.kind === 'result') {
      // A result cell can never be edited: point at the source and select it,
      // then continue typing there if the user already typed a character.
      setMessage(state.selected + ' 是数组结果格，不能直接编辑；已选中源格 ' + info.source);
      select(info.source, true);
      const src = state.grid[info.source];
      const node = cellAt(info.source);
      if (!src || !node) return;
      if (typeof initial === 'string') {
        openEditor(node, initial, true);
      }
      return;
    }
    const node = cellAt(state.selected);
    if (!node) return;
    let value;
    let selectAll = false;
    if (typeof initial === 'string') {
      value = initial;
      selectAll = true;
    } else if (info && info.kind === 'text') {
      value = info.text;
    } else if (info && info.raw) {
      value = info.raw;
    } else {
      value = '';
    }
    openEditor(node, value, selectAll);
  }

  function openEditor(node, value, selectAll) {
    const rect = editorRect(node);
    state.editing = true;
    el.editor.hidden = false;
    el.editor.style.left = rect.left + 'px';
    el.editor.style.top = rect.top + 'px';
    el.editor.style.width = (rect.width + 90) + 'px';
    el.editor.style.height = rect.height + 'px';
    el.editor.value = value;
    el.editor.focus();
    if (selectAll) el.editor.setSelectionRange(value.length, value.length);
    else el.editor.select();
  }

  function cancelEditing() {
    if (!state.editing) return;
    state.editing = false;
    el.editor.hidden = true;
    el.editor.value = '';
    el.grid.focus({preventScroll: true});
    syncFormulaBar();
  }

  async function commitEditing(value) {
    const addr = state.selected;
    if (!state.editing) return;
    state.editing = false;
    el.editor.hidden = true;
    const trimmed = (value || '').trim();
    const out = await act({op: 'edit', cell: addr, text: trimmed});
    el.grid.focus({preventScroll: true});
    if (out && !out.ok && out.message && /源格/.test(out.message)) {
      selectSourceFromMessage(out.message);
    }
  }

  function selectSourceFromMessage(message) {
    const m = /源格\s+([A-Za-z]+\d+)/.exec(message || '');
    if (m) {
      select(m[1].toUpperCase(), true);
      return true;
    }
    return false;
  }

  async function clearSelected() {
    const addr = state.selected;
    const info = state.grid[addr];
    if (!info) return;
    await act({op: 'clear', cell: addr});
  }

  // ---------- move mode ----------

  function beginMove() {
    const info = state.grid[state.selected];
    if (!info) {
      setMessage('选中的单元格为空，无法移动');
      return;
    }
    state.moveFrom = state.selected;
    el.moveBanner.hidden = false;
    el.grid.classList.add('moving');
    setMessage('');
  }

  function endMove() {
    state.moveFrom = null;
    el.moveBanner.hidden = true;
    el.grid.classList.remove('moving');
  }

  async function commitMove(to) {
    const from = state.moveFrom;
    endMove();
    if (!from || to === from) return;
    const out = await act({op: 'move', from, to});
    if (out && out.ok) select(to, true);
  }

  // ---------- shortcuts ----------

  function onGridKeydown(ev) {
    if (state.editing) return;
    const key = ev.key;
    if (key === 'Enter') {
      ev.preventDefault();
      startEditing();
      return;
    }
    if (key === 'F2') {
      ev.preventDefault();
      startEditing();
      return;
    }
    if (key === 'Delete' || key === 'Backspace') {
      ev.preventDefault();
      clearSelected().then(() => el.grid.focus({preventScroll: true}));
      return;
    }
    if (key === 'Escape') {
      if (state.moveFrom) {
        endMove();
        setMessage('已取消移动');
      }
      return;
    }
    if (key === 'm' || key === 'M') {
      ev.preventDefault();
      beginMove();
      return;
    }
    const moves = {
      ArrowUp: [-1, 0], ArrowDown: [1, 0], ArrowLeft: [0, -1], ArrowRight: [0, 1],
      Tab: [0, 1], 'Tab+Shift': [0, -1],
    };
    if (key === 'Tab' && ev.shiftKey) {
      ev.preventDefault();
      select(moveAddr(state.selected, 0, -1), true);
      return;
    }
    if (moves[key]) {
      ev.preventDefault();
      select(moveAddr(state.selected, moves[key][0], moves[key][1]), true);
      return;
    }
    // Any printable character starts editing with that character.
    if (key.length === 1 && !ev.ctrlKey && !ev.metaKey && !ev.altKey) {
      ev.preventDefault();
      startEditing(key);
      return;
    }
    if ((ev.metaKey || ev.ctrlKey) && key.toLowerCase() === 'z') {
      ev.preventDefault();
      if (ev.shiftKey) act({op: 'redo'}).then(() => select(state.selected, true));
      else act({op: 'undo'}).then(() => select(state.selected, true));
    }
  }

  function onCellMouseDown(ev) {
    const target = ev.target.closest('.cell');
    if (!target) return;
    if (ev.button !== 0) return;
    if (state.moveFrom) {
      ev.preventDefault();
      commitMove(target.dataset.addr);
      return;
    }
    if (state.editing) {
      // Commit the in-progress edit before moving selection elsewhere.
      const value = el.editor.value;
      commitEditing(value);
    }
    select(target.dataset.addr, true);
  }

  function onCellDoubleClick(ev) {
    const target = ev.target.closest('.cell');
    if (!target) return;
    if (state.moveFrom) return;
    select(target.dataset.addr, true);
    startEditing();
  }

  function onCellAuxClick(ev) {
    // Right-click on a result cell selects its source: the quickest way to
    // reach the editable cell that owns the rectangle.
    const target = ev.target.closest('.cell');
    if (!target) return;
    if (state.moveFrom) return;
    const info = state.grid[target.dataset.addr];
    if (!info || info.kind !== 'result') return;
    ev.preventDefault();
    select(target.dataset.addr, true);
    setMessage(target.dataset.addr + ' 结果格；已选中源格 ' + info.source);
    select(info.source, true);
  }

  // ---------- wiring ----------

  function bind() {
    el.grid.addEventListener('keydown', onGridKeydown);
    el.grid.addEventListener('mousedown', onCellMouseDown);
    el.grid.addEventListener('dblclick', onCellDoubleClick);
    el.grid.addEventListener('contextmenu', onCellAuxClick);

    el.editor.addEventListener('keydown', (ev) => {
      if (ev.key === 'Enter') {
        ev.preventDefault();
        commitEditing(el.editor.value);
      } else if (ev.key === 'Escape') {
        ev.preventDefault();
        cancelEditing();
      } else if (ev.key === 'Tab') {
        ev.preventDefault();
        commitEditing(el.editor.value);
      }
    });
    el.editor.addEventListener('blur', () => {
      if (state.editing) commitEditing(el.editor.value);
    });

    el.input.addEventListener('keydown', (ev) => {
      if (ev.key === 'Enter') {
        ev.preventDefault();
        const value = el.input.value;
        act({op: 'edit', cell: state.selected, text: value.trim()}).then((out) => {
          if (out && !out.ok && out.message) {
            const m = /源格\s+([A-Z]+\d+)/.exec(out.message);
            if (m) select(m[1], true);
          }
          el.grid.focus({preventScroll: true});
        });
      } else if (ev.key === 'Escape') {
        ev.preventDefault();
        syncFormulaBar();
        el.grid.focus({preventScroll: true});
      }
    });

    el.undo.addEventListener('click', () => act({op: 'undo'}).then(() => select(state.selected, true)));
    el.redo.addEventListener('click', () => act({op: 'redo'}).then(() => select(state.selected, true)));
    el.moveBtn.addEventListener('click', beginMove);
    el.reset.addEventListener('click', () => {
      act({op: 'reset'}).then(() => select('A1', true));
    });

    window.addEventListener('resize', () => {
      if (state.editing) cancelEditing();
    });
  }

  function init() {
    el.gridEl = document.getElementById('grid');
    el.colHeads = document.getElementById('col-heads');
    el.rowHeads = document.getElementById('row-heads');
    el.sheetWrap = document.getElementById('sheet-wrap');
    el.addr = document.getElementById('addr');
    el.input = document.getElementById('formula-input');
    el.badge = document.getElementById('kind-badge');
    el.message = document.getElementById('message');
    el.hint = document.getElementById('hint');
    el.editor = document.getElementById('cell-editor');
    el.undo = document.getElementById('btn-undo');
    el.redo = document.getElementById('btn-redo');
    el.moveBtn = document.getElementById('btn-move');
    el.reset = document.getElementById('btn-reset');
    el.moveBanner = document.getElementById('move-banner');
    el.grid = el.gridEl;
    defaultHint = el.hint.textContent;
    buildGrid();
    bind();
    select('A1');
    loadState();
  }

  // Expose a minimal handle for browser-context demonstrations.
  window.fingrid = {
    select,
    state,
    async edit(addr, text) {
      select(addr);
      return act({op: 'edit', cell: addr, text});
    },
    async move(from, to) { return act({op: 'move', from, to}); },
    async undo() { return act({op: 'undo'}); },
    async redo() { return act({op: 'redo'}); },
    async reset() { return act({op: 'reset'}); },
    display(addr) {
      const info = state.grid[addr];
      return info ? info.text : '';
    },
  };

  document.addEventListener('DOMContentLoaded', init);
})();
