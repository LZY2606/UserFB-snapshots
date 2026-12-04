/**
 * app/merged-table-page.mjs
 *
 * Operable demo page for app/merged-table.mjs (see app/merged-table.html).
 * Uses the fixed vendor Quill build (window.Quill loaded by the page) and
 * the shared createEditor() factory. All table operations go through the
 * extended module's getGrid / mergeCells / splitCell and the existing
 * row/column module methods.
 */
import { register } from './merged-table.mjs';
import { createEditor } from './workspace.mjs';

register(window.Quill);

const $ = (id) => document.getElementById(id);
const statusEl = $('status');

function setStatus(message, kind) {
  statusEl.textContent = message;
  statusEl.className = kind === 'ok' ? 'ok' : kind === 'fail' ? 'fail' : '';
}

// Keep the editor selection when clicking toolbar buttons.
document.querySelectorAll('.toolbar button').forEach((button) => {
  button.addEventListener('mousedown', (event) => event.preventDefault());
});

const quill = createEditor($('editor'));
const table = quill.getModule('table');
const Delta = window.Quill.import('delta');
const STORAGE_KEY = 'quill-merged-table-demo';

let reopenQuill = null;
let pick = null; // { a: {r,c}, b: {r,c} | null }

function desc(tableId, cellId, row, col, rowspan = 1, colspan = 1) {
  return { tableId, cellId, row, col, rowspan, colspan };
}

function addParagraph(delta, descriptor, text, attrs) {
  if (text != null) delta.insert(text, attrs || undefined);
  delta.insert('\n', { table: descriptor });
}

function buildSampleTable(rows = 3, cols = 3, tableId = 'DEMO') {
  const delta = new Delta();
  for (let r = 0; r < rows; r += 1) {
    for (let c = 0; c < cols; c += 1) {
      addParagraph(
        delta,
        desc(tableId, `D${r}${c}`, r, c),
        `R${r}C${c}`,
      );
    }
  }
  quill.setContents(delta);
  pick = null;
  clearPickHighlight();
  renderReport();
}

function tableElement() {
  return quill.root.querySelector('table');
}

function clearPickHighlight() {
  quill.root.querySelectorAll('td.mt-pick').forEach((td) => td.classList.remove('mt-pick'));
}

function highlightRect(rect) {
  clearPickHighlight();
  const el = tableElement();
  if (!el) return;
  const grid = table.getGrid(el);
  const ownerIds = new Set();
  for (let r = rect.top; r < rect.bottom; r += 1) {
    for (let c = rect.left; c < rect.right; c += 1) {
      const id = grid.slots[r] && grid.slots[r][c];
      if (id) ownerIds.add(id);
    }
  }
  quill.root.querySelectorAll('td').forEach((td) => {
    const blot = window.Quill.find(td);
    const d = blot && blot.descriptor ? blot.descriptor() : null;
    if (d && ownerIds.has(d.cellId)) td.classList.add('mt-pick');
  });
}

function rectFromPicks() {
  if (!pick || !pick.a || !pick.b) return null;
  const { a, b } = pick;
  return {
    top: Math.min(a.r, b.r),
    left: Math.min(a.c, b.c),
    bottom: Math.max(a.r, b.r) + 1,
    right: Math.max(a.c, b.c) + 1,
  };
}

function readRectInputs() {
  const top = Number($('rect-top').value);
  const left = Number($('rect-left').value);
  const bottom = Number($('rect-bottom').value);
  const right = Number($('rect-right').value);
  if ([top, left, bottom, right].some((v) => !Number.isInteger(v))) return null;
  return { top, left, bottom, right };
}

function renderReport(targetQuill = quill, label = 'main') {
  const el = targetQuill.root.querySelector('table');
  const report = $('grid-report');
  if (!el) {
    report.textContent = `（${label} 中暂无表格）`;
    return null;
  }
  const grid = targetQuill.getModule('table').getGrid(el);
  report.textContent = JSON.stringify(
    {
      source: label,
      rows: grid.rows,
      cols: grid.cols,
      valid: grid.valid,
      slots: grid.slots,
      anchors: grid.anchors.map((a) => ({
        cellId: a.cellId,
        row: a.row,
        col: a.col,
        rowspan: a.rowspan,
        colspan: a.colspan,
      })),
    },
    null,
    2,
  );
  return grid;
}

function saveJson() {
  const json = JSON.stringify(quill.getContents());
  $('saved-json').value = json;
  try {
    localStorage.setItem(STORAGE_KEY, json);
  } catch {
    // localStorage may be unavailable (file:// in some configurations); textarea still holds it.
  }
  return json;
}

function reopenSaved(jsonText) {
  const json = jsonText || $('saved-json').value || localStorage.getItem(STORAGE_KEY);
  if (!json) {
    setStatus('没有可重开的内容：请先点击“保存 JSON”或“一键演示”。', 'fail');
    return;
  }
  let delta;
  try {
    delta = JSON.parse(json);
  } catch (err) {
    setStatus(`保存的 JSON 无法解析：${err.message}`, 'fail');
    return;
  }
  if (!reopenQuill) {
    reopenQuill = createEditor($('reopen-editor'));
  }
  reopenQuill.setContents(delta);
  const grid = renderReport(reopenQuill, 'reopened');
  const tdCount = reopenQuill.root.querySelectorAll('td').length;
  setStatus(
    grid && grid.valid
      ? `已在下方编辑器重开：网格 ${grid.rows}×${grid.cols}，锚点格 ${grid.anchors.length} 个，DOM td ${tdCount} 个，标识与跨度已重建。`
      : '已重开，但网格校验未通过，请查看下方报告。',
    grid && grid.valid ? 'ok' : 'fail',
  );
}

// ---- cell click rectangle picking -------------------------------------
quill.root.addEventListener('click', (event) => {
  const td = event.target.closest ? event.target.closest('td') : null;
  if (!td || !quill.root.contains(td)) return;
  const blot = window.Quill.find(td);
  const d = blot && typeof blot.descriptor === 'function' ? blot.descriptor() : null;
  if (!d) return;
  const pos = { r: d.row, c: d.col };
  if (!pick || !pick.a || pick.b) {
    pick = { a: pos, b: null };
    clearPickHighlight();
    td.classList.add('mt-pick');
    setStatus(`已选起点 (row=${pos.r}, col=${pos.c})；再点击另一个格子作为终点。`);
  } else {
    pick.b = pos;
    const rect = rectFromPicks();
    $('rect-top').value = rect.top;
    $('rect-left').value = rect.left;
    $('rect-bottom').value = rect.bottom;
    $('rect-right').value = rect.right;
    highlightRect(rect);
    setStatus(`已选矩形 ${JSON.stringify(rect)}（半开区间）。点击“合并所选矩形”。`);
  }
});

$('btn-clear-pick').addEventListener('click', () => {
  pick = null;
  clearPickHighlight();
  setStatus('已清除格选。');
});

// ---- merge / split ----------------------------------------------------
$('btn-merge').addEventListener('click', () => {
  const rect = rectFromPicks() || readRectInputs();
  if (!rect) {
    setStatus('请先点击两个格子选择矩形，或填写完整的整数坐标。', 'fail');
    return;
  }
  const ok = table.mergeCells(tableElement(), rect);
  if (ok) {
    setStatus(`合并成功：${JSON.stringify(rect)}（保留左上格 cellId，内容按行优先搬入）。可用 Ctrl/⌘+Z 撤销。`, 'ok');
    pick = null;
    clearPickHighlight();
    renderReport();
  } else {
    setStatus('合并被拒绝：矩形必须包含至少两个完整格，且不能切穿已有 rowspan/colspan、越界或使用非整数坐标；内容、选区和历史均未改变。', 'fail');
  }
});

$('btn-merge-rect').addEventListener('click', () => {
  const rect = readRectInputs();
  if (!rect) {
    setStatus('坐标必须都是非负整数，且 bottom>top、right>left。', 'fail');
    return;
  }
  const ok = table.mergeCells(tableElement(), rect);
  setStatus(
    ok ? `按坐标合并成功：${JSON.stringify(rect)}` : '合并被拒绝（边界切穿跨度 / 越界 / 不足两个完整格 / 网格错误）。',
    ok ? 'ok' : 'fail',
  );
  if (ok) {
    pick = null;
    clearPickHighlight();
    renderReport();
  }
});

function splitAt(row, col) {
  const ok = table.splitCell(tableElement(), row, col);
  setStatus(
    ok
      ? `拆分成功：位置 (${row}, ${col}) 所属合并格已拆为 1×1；左上格保留全部内容与 cellId，其余位置为新空格和新标识。`
      : `拆分被拒绝：(${row}, ${col}) 不在网格内、坐标非整数，或该位置本就是 1×1 格。`,
    ok ? 'ok' : 'fail',
  );
  if (ok) renderReport();
  return ok;
}

$('btn-split').addEventListener('click', () => {
  const range = quill.getSelection();
  const resolved = table.getTable(range);
  const cell = resolved && resolved[2];
  if (!cell || typeof cell.descriptor !== 'function') {
    setStatus('请先把光标放在要拆分的合并格内（或使用右侧坐标拆分）。', 'fail');
    return;
  }
  const d = cell.descriptor();
  splitAt(d.row, d.col);
});

$('btn-split-at').addEventListener('click', () => {
  const row = Number($('split-row').value);
  const col = Number($('split-col').value);
  if (!Number.isInteger(row) || !Number.isInteger(col) || row < 0 || col < 0) {
    setStatus('拆分行/列必须是非负整数。', 'fail');
    return;
  }
  splitAt(row, col);
});

// ---- existing row/column operations (plain tables; span tables refuse) -
$('btn-insert').addEventListener('click', () => {
  buildSampleTable(3, 3);
  setStatus('已插入 3×3 示例表格（增强描述符格式，每格一段）。', 'ok');
});

$('btn-row-above').addEventListener('click', () => { table.insertRowAbove(); renderReport(); setStatus('已在光标所在行上方插入一行（含跨度表会明确拒绝且不改状态）。'); });
$('btn-row-below').addEventListener('click', () => { table.insertRowBelow(); renderReport(); setStatus('已在光标所在行下方插入一行。'); });
$('btn-col-left').addEventListener('click', () => { table.insertColumnLeft(); renderReport(); setStatus('已在光标所在列左侧插入一列。'); });
$('btn-col-right').addEventListener('click', () => { table.insertColumnRight(); renderReport(); setStatus('已在光标所在列右侧插入一列。'); });
$('btn-del-row').addEventListener('click', () => {
  const ok = table.deleteRow();
  renderReport();
  setStatus(ok === false ? '删除行被拒绝：当前表含跨度或没有可用选区，状态未改变。' : '已删除光标所在行。', ok ? 'ok' : 'fail');
});
$('btn-del-col').addEventListener('click', () => {
  const ok = table.deleteColumn();
  renderReport();
  setStatus(ok === false ? '删除列被拒绝：当前表含跨度或没有可用选区，状态未改变。' : '已删除光标所在列。', ok ? 'ok' : 'fail');
});

// ---- save / reopen / one-click demo ----------------------------------
$('btn-save').addEventListener('click', () => {
  const json = saveJson();
  setStatus(`已保存 Delta JSON（${json.length} 字符）到文本框和 localStorage。`, 'ok');
});

$('btn-reopen').addEventListener('click', () => reopenSaved());

$('btn-demo').addEventListener('click', () => {
  try {
    // 1) fresh 3x3 table
    buildSampleTable(3, 3, 'DEMO');
    // 2) merge the top-left 2x2 rectangle (D00,D01,D10,D11)
    const merged = table.mergeCells(tableElement(), { top: 0, left: 0, bottom: 2, right: 2 });
    if (!merged) throw new Error('demo merge rejected');
    // 3) edit inside the merged keeper: append a bold paragraph/text run
    const keeper = quill.root.querySelector('td[data-cell-id="D00"]');
    const paragraphs = keeper.querySelectorAll('p');
    const lastP = paragraphs[paragraphs.length - 1];
    const lastBlot = window.Quill.find(lastP);
    const insertPos = lastBlot.offset(quill.scroll) + lastP.textContent.length;
    quill.insertText(insertPos, '（合并后编辑的粗体内容）', { bold: true }, window.Quill.sources.USER);
    // 4) save
    const json = saveJson();
    // 5) reopen in a fresh editor
    if (!reopenQuill) reopenQuill = createEditor($('reopen-editor'));
    reopenQuill.setContents(JSON.parse(json));
    const grid = renderReport(reopenQuill, 'reopened');
    setStatus(
      `一键演示完成：2×2 合并=${merged}，编辑与粗体已写入；保存后重开网格 ${grid.rows}×${grid.cols}，` +
      `R00/D00 跨度=${grid.anchors.find((a) => a.cellId === 'D00')?.colspan}，td=${reopenQuill.root.querySelectorAll('td').length}。`,
      'ok',
    );
  } catch (err) {
    console.error('[merged-table-page] demo failed', err);
    setStatus(`一键演示失败：${err.message}`, 'fail');
  }
});

// ---- initial content --------------------------------------------------
buildSampleTable(3, 3, 'DEMO');
setStatus('页面就绪：可点击格子选择矩形后合并，或直接使用坐标/按钮；也可运行一键演示。');
