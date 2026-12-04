// 浏览器布局编辑器 + 本地模拟器的 UI 装配。
// 运行时与校验规则全部来自 ./engine.mjs（与 test/checks.mjs 同一份真实实现）；
// 保存时把布局 POST 给 Go 校验服务 /api/validate，error 级发现会拒绝写入。
import {
  LAYERS,
  KEY_ROWS,
  keyCapLabel,
  createSeedLayout,
  createSession,
  validateLayout,
  codePoints,
  newId,
} from './engine.mjs';

const STORAGE_KEY = 'deadkey-studio:layout:v1';
const $ = (id) => document.getElementById(id);

// ---------------- 全局状态 ----------------
let layout = loadInitialLayout();
let session = createSession(layout);
let editorLayer = 'default'; // 边表当前编辑的层过滤
let pickingEdgeId = null; // 正在拾取按键的边 id
let shiftLatch = false; // 屏幕 Shift 键的锁定（点按切换）
let physicalShift = false; // 物理 Shift 按住状态
let lastReport = null; // 最近一次校验报告（Go 优先，离线时本地镜像）
let traceLines = [];
let validationTimer = null;
let toastTimer = null;

const keyboardEl = $('keyboard');
const traceListEl = $('traceList');

// ---------------- 工具 ----------------
function escapeHtml(s) {
  return String(s ?? '')
    .replaceAll('&', '&amp;')
    .replaceAll('<', '&lt;')
    .replaceAll('>', '&gt;')
    .replaceAll('"', '&quot;')
    .replaceAll("'", '&#39;');
}

function toast(message, kind = 'info') {
  const host = $('toastHost');
  const el = document.createElement('div');
  el.className = `toast ${kind === 'ok' ? 'ok' : kind === 'err' ? 'err' : ''}`;
  el.textContent = message;
  host.appendChild(el);
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => {
    el.style.opacity = '0';
    el.style.transition = 'opacity .2s';
    setTimeout(() => el.remove(), 220);
  }, 3600);
}

function loadInitialLayout() {
  try {
    const raw = localStorage.getItem(STORAGE_KEY);
    if (raw) {
      const parsed = JSON.parse(raw);
      if (parsed && Array.isArray(parsed.states) && Array.isArray(parsed.edges) && Array.isArray(parsed.layers)) {
        return parsed; // 保存重开：原样恢复，状态身份 id 不变
      }
    }
  } catch (err) {
    console.warn('读取本地布局失败，改用材料示例', err);
  }
  return createSeedLayout();
}

function persistLayout() {
  localStorage.setItem(STORAGE_KEY, JSON.stringify(layout));
}

function setServiceStatus(ok) {
  const pill = $('servicePill');
  const text = $('serviceText');
  pill.classList.remove('pill-ok', 'pill-bad', 'pill-unknown');
  if (ok) {
    pill.classList.add('pill-ok');
    text.textContent = 'Go 校验服务已连接';
  } else {
    pill.classList.add('pill-bad');
    text.textContent = 'Go 服务未连接（本地镜像校验兜底）';
  }
}

// ---------------- Go 校验服务 ----------------
async function fetchGoValidation() {
  const res = await fetch('/api/validate', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(layout),
  });
  if (!res.ok) throw new Error(`validate HTTP ${res.status}`);
  return res.json();
}

async function checkHealth() {
  try {
    const res = await fetch('/api/health');
    const j = await res.json();
    setServiceStatus(Boolean(j.ok));
  } catch {
    setServiceStatus(false);
  }
}

function scheduleValidation() {
  clearTimeout(validationTimer);
  validationTimer = setTimeout(runValidation, 320);
}

async function runValidation() {
  let report;
  try {
    report = await fetchGoValidation();
    setServiceStatus(true);
  } catch (err) {
    console.warn('Go 校验不可达，使用浏览器内同规则校验', err);
    report = validateLayout(layout);
    setServiceStatus(false);
  }
  lastReport = report;
  renderValidation(report);
  highlightDuplicateRows(report);
}

async function onSave() {
  let report;
  try {
    report = await fetchGoValidation();
    setServiceStatus(true);
  } catch (err) {
    report = validateLayout(layout);
    setServiceStatus(false);
    toast('Go 校验服务不可达，已改用浏览器内同规则校验', 'err');
  }
  lastReport = report;
  renderValidation(report);
  highlightDuplicateRows(report);
  if (!report.valid) {
    const errs = report.findings.filter((f) => f.severity === 'error').length;
    toast(`校验未通过（${errs} 个错误）：相同状态同键重复边 / 悬空引用 / 无出口环等，已拒绝保存`, 'err');
    return;
  }
  persistLayout();
  const warns = report.findings.filter((f) => f.severity === 'warning').length;
  toast(`已保存到本机浏览器（${layout.states.length} 个状态、${layout.edges.length} 条边，状态 ID 保持不变）${warns ? `；另有 ${warns} 条不可达提醒` : ''}`, 'ok');
}

// ---------------- 渲染：布局信息 / 状态表 ----------------
function renderMeta() {
  $('layoutName').value = layout.name || '';
}

function renderStates() {
  const body = $('statesBody');
  body.innerHTML = '';
  const referenced = new Set();
  for (const e of layout.edges) {
    referenced.add(e.from);
    referenced.add(e.to);
  }
  for (const st of layout.states) {
    const tr = document.createElement('tr');
    const isRoot = st.root === true;
    const canDelete = !isRoot && !referenced.has(st.id);
    tr.innerHTML = `
      <td><span class="cell-id">${escapeHtml(st.id)}</span>${isRoot ? ' <span class="tag tag-root">根</span>' : ''}</td>
      <td><input type="text" data-state-id="${escapeHtml(st.id)}" data-field="name" value="${escapeHtml(st.name || '')}" aria-label="状态名称" /></td>
      <td><input type="text" class="cell-fb" data-state-id="${escapeHtml(st.id)}" data-field="fallback" value="${escapeHtml(st.fallback || '')}" placeholder="如 ´" aria-label="回退文本" /></td>
      <td>${isRoot ? '<span class="tag tag-root">根状态</span>' : '<span class="tag tag-prefix">前缀状态</span>'}</td>
      <td><div class="row-actions">
        <button type="button" class="btn btn-danger" data-del-state="${escapeHtml(st.id)}" ${canDelete ? '' : 'disabled'}
          title="${isRoot ? '根状态不可删除' : referenced.has(st.id) ? '该状态仍被边引用，请先删除相关边' : '删除状态'}">删除</button>
      </div></td>`;
    body.appendChild(tr);
  }
}

// ---------------- 渲染：边表 ----------------
function keyOptions(selectedCode) {
  let html = '';
  for (const row of KEY_ROWS) {
    for (const k of row.keys) {
      const label = `${k.d} / ${k.s}`;
      html += `<option value="${escapeHtml(k.code)}"${k.code === selectedCode ? ' selected' : ''}>${escapeHtml(label)}（${escapeHtml(k.code)}）</option>`;
    }
  }
  if (selectedCode && !KEY_ROWS.some((r) => r.keys.some((k) => k.code === selectedCode))) {
    html += `<option value="${escapeHtml(selectedCode)}" selected>${escapeHtml(selectedCode)}（自定义）</option>`;
  }
  return html;
}

function stateOptions(selectedId) {
  return layout.states
    .map((s) => `<option value="${escapeHtml(s.id)}"${s.id === selectedId ? ' selected' : ''}>${escapeHtml(s.name || s.id)}（${escapeHtml(s.id)}）</option>`)
    .join('');
}

function renderEdges() {
  const body = $('edgesBody');
  body.innerHTML = '';
  const dupEdgeIds = new Set(
    (lastReport?.findings || [])
      .filter((f) => f.code === 'duplicate-edge')
      .map((f) => f.edgeId),
  );
  const edges = layout.edges.filter((e) => e.layer === editorLayer);
  if (edges.length === 0) {
    const tr = document.createElement('tr');
    tr.innerHTML = `<td colspan="6" class="hint" style="padding:14px">当前「${editorLayer === 'default' ? '默认层' : 'Shift 层'}」还没有边。点“＋ 添加边”，或切换到另一层编辑。</td>`;
    body.appendChild(tr);
  }
  for (const e of edges) {
    const tr = document.createElement('tr');
    tr.dataset.edgeId = e.id;
    if (dupEdgeIds.has(e.id)) tr.classList.add('row-duplicate');
    const picking = pickingEdgeId === e.id;
    tr.innerHTML = `
      <td><select data-edge-id="${escapeHtml(e.id)}" data-edge-field="from" aria-label="来源状态">${stateOptions(e.from)}</select></td>
      <td>
        <select data-edge-id="${escapeHtml(e.id)}" data-edge-field="layer" aria-label="层">
          ${LAYERS.map((l) => `<option value="${l.id}"${e.layer === l.id ? ' selected' : ''}>${l.label}</option>`).join('')}
        </select>
      </td>
      <td>
        <div style="display:flex;gap:6px;align-items:center">
          <select data-edge-id="${escapeHtml(e.id)}" data-edge-field="code" aria-label="按键">${keyOptions(e.code)}</select>
          <button type="button" class="btn-pick ${picking ? 'is-picking' : ''}" data-pick-edge="${escapeHtml(e.id)}">${picking ? '点键盘…' : '拾取'}</button>
        </div>
        ${dupEdgeIds.has(e.id) ? '<div class="dup-flag">⚠ 与同状态同键的另一条边冲突，保存将被拒绝</div>' : ''}
      </td>
      <td>
        <select class="kind-select" data-edge-id="${escapeHtml(e.id)}" data-edge-field="kind" aria-label="边类型">
          <option value="prefix"${e.kind === 'prefix' ? ' selected' : ''}>prefix 进入前缀</option>
          <option value="commit"${e.kind === 'commit' ? ' selected' : ''}>commit 提交字符串</option>
        </select>
      </td>
      <td>
        <div class="cell-output">
          ${
            e.kind === 'commit'
              ? `<input type="text" data-edge-id="${escapeHtml(e.id)}" data-edge-field="output" value="${escapeHtml(e.output || '')}" placeholder="提交的字符串，如 á" aria-label="提交字符串" />
                 <span class="out-preview">预览：${escapeHtml(e.output || '（空）')}</span>`
              : `<span class="tag tag-prefix">继续前缀</span>`
          }
          <select data-edge-id="${escapeHtml(e.id)}" data-edge-field="to" aria-label="目标状态">${stateOptions(e.to)}</select>
        </div>
      </td>
      <td><button type="button" class="btn btn-danger" data-del-edge="${escapeHtml(e.id)}">删除</button></td>`;
    body.appendChild(tr);
  }
  $('pickHint').textContent = pickingEdgeId
    ? '拾取模式：现在点击右侧模拟键盘上的任意键，即可把该 code 填入选中的边（层以本行的层选择为准）；按 Esc 取消拾取。'
    : '也可点“拾取按键”后，在右侧模拟键盘上点一个键来填入 code。';
}

function highlightDuplicateRows(report) {
  const ids = new Set((report?.findings || []).filter((f) => f.code === 'duplicate-edge').map((f) => f.edgeId));
  document.querySelectorAll('#edgesBody tr[data-edge-id]').forEach((tr) => {
    tr.classList.toggle('row-duplicate', ids.has(tr.dataset.edgeId));
    const flag = tr.querySelector('.dup-flag');
    if (ids.has(tr.dataset.edgeId) && !flag) {
      const td = tr.querySelector('td:nth-child(3)');
      const div = document.createElement('div');
      div.className = 'dup-flag';
      div.textContent = '⚠ 与同状态同键的另一条边冲突，保存将被拒绝';
      td.appendChild(div);
    }
  });
}

// ---------------- 渲染：虚拟键盘 ----------------
function renderKeyboard() {
  keyboardEl.innerHTML = '';

  const controlRow = document.createElement('div');
  controlRow.className = 'kbd-row kbd-row-controls';
  controlRow.innerHTML = `
    <button type="button" class="keycap keycap-control" data-control="escape" title="Escape：丢掉前缀">
      <span class="k-cap">Esc</span>
    </button>
    <button type="button" class="keycap keycap-control keycap-back" data-control="backspace" title="Backspace：前缀回退一级">
      <span class="k-cap">⌫ Backspace</span>
    </button>`;
  keyboardEl.appendChild(controlRow);

  for (const row of KEY_ROWS) {
    const rowEl = document.createElement('div');
    rowEl.className = 'kbd-row';
    if (row.id === 'qw3') {
      rowEl.insertAdjacentHTML('beforeend', '');
      const leftShift = document.createElement('button');
      leftShift.type = 'button';
      leftShift.className = 'keycap is-mod keycap-shift';
      leftShift.dataset.mod = 'shift';
      leftShift.innerHTML = '<span class="k-shift">Shift</span><span class="k-def">⇧</span>';
      rowEl.appendChild(leftShift);
    }
    for (const k of row.keys) {
      const cap = document.createElement('button');
      cap.type = 'button';
      cap.className = 'keycap' + (k.wide ? ' wide' : '') + (k.code === 'Space' ? ' k-space' : '');
      cap.dataset.code = k.code;
      if (k.cap) {
        cap.innerHTML = `<span class="k-cap">${escapeHtml(k.cap)}</span>`;
      } else {
        cap.innerHTML = `<span class="k-shift">${escapeHtml(k.s)}</span><span class="k-def">${escapeHtml(k.d)}</span>`;
      }
      rowEl.appendChild(cap);
    }
    if (row.id === 'qw3') {
      const rightShift = document.createElement('button');
      rightShift.type = 'button';
      rightShift.className = 'keycap is-mod keycap-shift';
      rightShift.dataset.mod = 'shift';
      rightShift.innerHTML = '<span class="k-shift">Shift</span><span class="k-def">⇧</span>';
      rowEl.appendChild(rightShift);
    }
    keyboardEl.appendChild(rowEl);
  }

  // 阻止指针按下时抢走焦点，保证物理键盘事件始终由文档处理器接收。
  // （监听绑定在持久的键盘容器上，只在 init 时注册一次，见文件末尾。）
  updateKeyboardState();
}

function updateKeyboardState(cand) {
  keyboardEl.dataset.activeLayer = session.layer;
  keyboardEl.dataset.shiftArmed = String(shiftLatch || physicalShift);
  const shiftCapOn = shiftLatch || physicalShift;
  keyboardEl.querySelectorAll('.keycap[data-mod="shift"]').forEach((b) => b.classList.toggle('is-armed', shiftCapOn));
  const candidates = cand || session.candidates();
  const codes = new Set();
  if (candidates.active) for (const e of candidates.edges) codes.add(e.code);
  keyboardEl.querySelectorAll('.keycap[data-code]').forEach((cap) => {
    cap.classList.toggle('is-candidate', codes.has(cap.dataset.code));
  });
}

function flashCap(code) {
  const cap = keyboardEl.querySelector(`.keycap[data-code="${CSS.escape(code)}"]`);
  if (!cap) return;
  cap.classList.add('is-down');
  setTimeout(() => cap.classList.remove('is-down'), 130);
}

function effectiveShift() {
  return Boolean(physicalShift || shiftLatch || session.layer === 'shift');
}

function onKeyboardClick(e) {
  const cap = e.target.closest('.keycap');
  if (!cap || !keyboardEl.contains(cap)) return;
  e.preventDefault();

  const code = cap.dataset.code;
  if (pickingEdgeId) {
    if (cap.dataset.control === 'escape') {
      pickingEdgeId = null;
      renderEdges();
      toast('已取消按键拾取');
      return;
    }
    if (code) assignPickedKey(code);
    return;
  }
  if (cap.dataset.control === 'escape') {
    handleResult(session.press({ code: 'Escape' }));
    return;
  }
  if (cap.dataset.control === 'backspace') {
    handleResult(session.press({ code: 'Backspace' }));
    return;
  }
  if (cap.dataset.mod === 'shift') {
    shiftLatch = !shiftLatch;
    updateKeyboardState();
    return;
  }
  const shift = effectiveShift();
  const res = session.press({ code, shift });
  cap.classList.add('is-down');
  setTimeout(() => cap.classList.remove('is-down'), 130);
  handleResult(res);
}

function assignPickedKey(code) {
  const edge = layout.edges.find((x) => x.id === pickingEdgeId);
  if (edge) {
    edge.code = code;
    toast(`已把按键 ${code} 填入边 ${edge.id}（${edge.from} / ${edge.layer}）`, 'ok');
  }
  pickingEdgeId = null;
  renderEdges();
  scheduleValidation();
}

// ---------------- 渲染：正文 / 候选预览 ----------------
function renderOutput() {
  $('docText').textContent = session.doc;
  $('codepoints').textContent = session.doc ? `正文码位 ${codePoints(session.doc)}` : '';
}

function renderPreview() {
  const cand = session.candidates();
  const view = $('previewView');
  if (!cand.active) {
    view.innerHTML =
      '<div class="preview-empty">当前在根状态：普通键直接输出文本。点击屏幕键盘上的死键（默认层 <code>\'</code> 或 Shift 层 <code>"</code>）进入前缀，这里会显示候选预览。</div>';
  } else {
    const st = cand.state;
    let html = `<div class="preview-state">
      <span class="p-name">前缀状态：${escapeHtml(st.name || st.id)}</span>
      <code>${escapeHtml(st.id)}</code>`;
    if (cand.fallback) {
      html += `<span class="p-fb" title="仅当此前缀中遇到未匹配的普通键时，才会先输出这段回退文本">${escapeHtml(cand.fallback)}<small> ${escapeHtml(codePoints(cand.fallback))}</small></span>`;
    } else {
      html += '<span class="p-fb-none">该状态未声明回退文本</span>';
    }
    html += '</div><div class="candidate-chips">';
    if (cand.edges.length === 0) {
      html += '<span class="preview-empty">没有定义后续边：按任意普通键会输出回退文本并回根重新处理该键。</span>';
    }
    for (const edge of cand.edges) {
      const label = keyCapLabel(edge.code, edge.layer);
      const layerMark = edge.layer === 'shift' ? '⇧ ' : '';
      if (edge.kind === 'commit') {
        html += `<span class="cand-chip" title="提交边 ${escapeHtml(edge.id)}"><span class="c-key">${layerMark}${escapeHtml(label)}</span><span class="c-arrow">→</span><span class="c-out">${escapeHtml(edge.output)}</span></span>`;
      } else {
        const target = layout.states.find((s) => s.id === edge.to);
        html += `<span class="cand-chip is-prefix-cand" title="前缀边 ${escapeHtml(edge.id)}"><span class="c-key">${layerMark}${escapeHtml(label)}</span><span class="c-arrow">→</span><span class="c-to">${escapeHtml(target?.name || edge.to)}</span></span>`;
      }
    }
    html += '</div>';
    view.innerHTML = html;
  }
  document.querySelectorAll('#layerSwitch .seg').forEach((b) => {
    b.classList.toggle('is-active', b.dataset.layer === session.layer);
  });
  updateKeyboardState(cand);
}

// ---------------- 轨迹 ----------------
function describeResult(res) {
  const keyText = res.code ? keyCapLabel(res.code, res.layer || 'default') : '';
  switch (res.type) {
    case 'prefix': {
      const st = layout.states.find((s) => s.id === res.to);
      return { kind: 't-prefix', text: `按 ${keyText}［${res.layer}］命中前缀边 ${res.edgeId} → 进入「${st?.name || res.to}」(${res.to})` };
    }
    case 'commit':
      return { kind: 't-commit', text: `按 ${keyText}［${res.layer}］命中提交边 ${res.edgeId} → 提交 ${JSON.stringify(res.output)}，转到 ${res.to}` };
    case 'literal':
      return { kind: 't-commit', text: `普通键 ${keyText}［${res.layer}］无根状态边 → 直接输出 ${JSON.stringify(res.text)}` };
    case 'fallback-reprocess': {
      const inner = res.inner;
      let innerText;
      if (inner.type === 'commit') innerText = `根状态提交 ${JSON.stringify(inner.output)}`;
      else if (inner.type === 'prefix') innerText = `根状态进入前缀 ${inner.to}`;
      else innerText = `根状态普通输出 ${JSON.stringify(inner.text)}`;
      return {
        kind: 't-fallback',
        text: `前缀「${res.fallbackStateId}」中按 ${keyText} 无匹配边 → 先输出回退 ${JSON.stringify(res.fallback)}，回根重处理同一键：${innerText}`,
      };
    }
    case 'escape':
      return { kind: 't-control', text: res.cancelled ? 'Escape：丢弃前缀，不输出回退文本，回到根' : 'Escape：当前已在根状态' };
    case 'backspace':
      if (res.mode === 'prefix-pop') return { kind: 't-control', text: `Backspace：前缀回退一级（弹出 ${res.removedStateId}）→ 当前 ${res.stateId}，正文不变` };
      if (res.mode === 'root-delete') return { kind: 't-control', text: `Backspace：根状态删除已提交字符 ${JSON.stringify(res.removed)}` };
      return { kind: 't-control', text: 'Backspace：根状态且正文为空' };
    case 'layer-switch':
      return { kind: 't-control', text: `切换布局层 → ${res.layer}${res.cancelled ? '：取消未完成前缀，不输出回退' : '（当前无前缀）'}` };
    case 'clear-doc':
      return { kind: 't-control', text: '清空正文（仅清空已提交内容，不影响布局表）' };
    default:
      return { kind: 't-control', text: JSON.stringify(res) };
  }
}

function handleResult(res) {
  renderOutput();
  renderPreview();
  const line = describeResult(res);
  traceLines.unshift({ kind: line.kind, text: line.text, time: new Date().toLocaleTimeString('zh-CN', { hour12: false }) });
  if (traceLines.length > 60) traceLines.pop();
  renderTrace();
}

function renderTrace() {
  traceListEl.innerHTML = traceLines
    .map((l) => `<li class="${l.kind}"><span class="t-time">${escapeHtml(l.time)}</span>${escapeHtml(l.text)}</li>`)
    .join('');
}

// ---------------- 校验结果渲染 ----------------
function renderValidation(report) {
  const summary = $('validationSummary');
  const list = $('findingsList');
  list.innerHTML = '';
  const errors = report.findings.filter((f) => f.severity === 'error');
  const warns = report.findings.filter((f) => f.severity === 'warning');
  summary.classList.remove('is-ok', 'is-error', 'is-warn');
  if (report.valid && report.findings.length === 0) {
    summary.classList.add('is-ok');
    summary.textContent = '✓ Go 校验通过：无重复边、状态全部可达、不存在无提交出口的环。';
  } else if (report.valid) {
    summary.classList.add('is-warn');
    summary.textContent = `校验通过，允许保存：${warns.length} 条提醒（不可达状态，不影响运行）。`;
  } else {
    summary.classList.add('is-error');
    summary.textContent = `✗ 校验未通过：${errors.length} 个错误${warns.length ? `、${warns.length} 个提醒` : ''}——请修复后再保存。`;
  }
  for (const f of report.findings) {
    const li = document.createElement('li');
    li.className = `finding ${f.severity}`;
    li.innerHTML = `<span class="f-icon" aria-hidden="true">${f.severity === 'error' ? '✕' : '!'}</span><span><span class="f-code">${escapeHtml(f.code)}</span>${escapeHtml(f.message)}</span>`;
    list.appendChild(li);
  }
}

// ---------------- 编辑器事件绑定 ----------------
$('layoutName').addEventListener('input', (e) => {
  layout.name = e.target.value;
});

$('statesBody').addEventListener('input', (e) => {
  const id = e.target.dataset.stateId;
  const field = e.target.dataset.field;
  if (!id || !field) return;
  const st = layout.states.find((s) => s.id === id);
  if (st) {
    st[field] = e.target.value;
    if (field === 'name') renderPreview();
  }
});

$('statesBody').addEventListener('click', (e) => {
  const btn = e.target.closest('[data-del-state]');
  if (!btn || btn.disabled) return;
  const id = btn.dataset.delState;
  if (layout.states.some((s) => s.root && s.id === id)) {
    toast('根状态不可删除', 'err');
    return;
  }
  if (layout.edges.some((x) => x.from === id || x.to === id)) {
    toast('该状态仍被边引用，请先删除或改道相关边', 'err');
    return;
  }
  layout.states = layout.states.filter((s) => s.id !== id);
  renderStates();
  renderPreview();
  scheduleValidation();
  toast(`已删除状态 ${id}`);
});

$('btnAddState').addEventListener('click', () => {
  const id = newId('st');
  layout.states.push({ id, name: `新前缀状态 ${layout.states.length}`, root: false, fallback: '' });
  renderStates();
  renderPreview();
  scheduleValidation();
  toast(`已添加状态 ${id}：填写名称与回退文本，再到边表连线`);
});

$('edgeLayerTabs').addEventListener('click', (e) => {
  const tab = e.target.closest('.tab');
  if (!tab) return;
  editorLayer = tab.dataset.layer;
  pickingEdgeId = null;
  document.querySelectorAll('#edgeLayerTabs .tab').forEach((t) => {
    const active = t.dataset.layer === editorLayer;
    t.classList.toggle('is-active', active);
    t.setAttribute('aria-selected', String(active));
  });
  renderEdges();
});

$('edgesBody').addEventListener('change', (e) => {
  const el = e.target;
  const id = el.dataset.edgeId;
  const field = el.dataset.edgeField;
  if (!id || !field) return;
  const edge = layout.edges.find((x) => x.id === id);
  if (!edge) return;
  edge[field] = el.value;
  if (field === 'kind') {
    if (edge.kind === 'commit' && typeof edge.output !== 'string') edge.output = '';
  }
  renderEdges();
  renderPreview();
  scheduleValidation();
});

$('edgesBody').addEventListener('input', (e) => {
  const el = e.target;
  if (el.dataset.edgeField !== 'output') return;
  const edge = layout.edges.find((x) => x.id === el.dataset.edgeId);
  if (edge) edge.output = el.value;
  const row = el.closest('tr');
  const preview = row?.querySelector('.out-preview');
  if (preview) preview.textContent = `预览：${el.value || '（空）'}`;
});

$('edgesBody').addEventListener('click', (e) => {
  const pickBtn = e.target.closest('[data-pick-edge]');
  if (pickBtn) {
    pickingEdgeId = pickingEdgeId === pickBtn.dataset.pickEdge ? null : pickBtn.dataset.pickEdge;
    renderEdges();
    if (pickingEdgeId) toast('拾取模式：点击右侧模拟键盘上的键');
    return;
  }
  const delBtn = e.target.closest('[data-del-edge]');
  if (delBtn) {
    const id = delBtn.dataset.delEdge;
    layout.edges = layout.edges.filter((x) => x.id !== id);
    if (pickingEdgeId === id) pickingEdgeId = null;
    renderEdges();
    renderPreview();
    scheduleValidation();
    toast(`已删除边 ${id}`);
  }
});

$('btnAddEdge').addEventListener('click', () => {
  const id = newId('ed');
  const firstPrefix = layout.states.find((s) => !s.root);
  const edge = {
    id,
    from: session.stateId !== session.rootId && layout.states.some((s) => s.id === session.stateId)
      ? session.stateId
      : (layout.states.find((s) => s.root)?.id || 'root'),
    layer: editorLayer,
    code: 'KeyA',
    kind: 'prefix',
    to: firstPrefix?.id || layout.states[0]?.id || 'root',
    output: '',
  };
  layout.edges.push(edge);
  renderEdges();
  renderPreview();
  scheduleValidation();
  toast(`已添加边 ${id}（${edge.from} / ${edge.layer} / KeyA），请选择按键与类型`);
});

$('btnValidate').addEventListener('click', runValidation);
$('btnSave').addEventListener('click', onSave);

$('btnClearDoc').addEventListener('click', () => {
  session.clearDoc();
  handleResult(session.last);
});

$('btnClearTrace').addEventListener('click', () => {
  traceLines = [];
  renderTrace();
});

$('layerSwitch').addEventListener('click', (e) => {
  const seg = e.target.closest('.seg');
  if (!seg) return;
  handleResult(session.switchLayer(seg.dataset.layer));
});

// 键盘上方的两个醒目控制按钮（与屏幕键盘内的 Esc/⌫ 键帽等价）。
document.querySelector('.kbd-toolbar').addEventListener('click', (e) => {
  const btn = e.target.closest('[data-action]');
  if (!btn) return;
  if (btn.dataset.action === 'escape') handleResult(session.press({ code: 'Escape' }));
  if (btn.dataset.action === 'backspace') handleResult(session.press({ code: 'Backspace' }));
});

$('btnLoadSeed').addEventListener('click', () => {
  if (!window.confirm('载入材料示例会替换当前编辑内容（未保存的改动将丢失）。继续？')) return;
  layout = createSeedLayout();
  session = createSession(layout);
  editorLayer = 'default';
  pickingEdgeId = null;
  shiftLatch = false;
  document.querySelectorAll('#edgeLayerTabs .tab').forEach((t) => {
    const active = t.dataset.layer === 'default';
    t.classList.toggle('is-active', active);
    t.setAttribute('aria-selected', String(active));
  });
  renderAll();
  runValidation();
  toast('已载入材料示例：acute 重音 + double 双前缀 + Shift 层', 'ok');
});

$('btnExport').addEventListener('click', () => {
  const blob = new Blob([JSON.stringify(layout, null, 2)], { type: 'application/json;charset=utf-8' });
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = `deadkey-layout-${new Date().toISOString().slice(0, 19).replaceAll(':', '-')}.json`;
  document.body.appendChild(a);
  a.click();
  a.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1500);
  toast('已导出布局 JSON（包含全部稳定状态 ID）', 'ok');
});

$('btnImport').addEventListener('click', () => $('importFile').click());
$('importFile').addEventListener('change', (e) => {
  const file = e.target.files?.[0];
  if (!file) return;
  const reader = new FileReader();
  reader.onload = () => {
    try {
      const parsed = JSON.parse(String(reader.result));
      if (!parsed || !Array.isArray(parsed.states) || !Array.isArray(parsed.edges) || !Array.isArray(parsed.layers)) {
        throw new Error('缺少 layers/states/edges');
      }
      layout = parsed;
      session = createSession(layout);
      editorLayer = 'default';
      pickingEdgeId = null;
      renderAll();
      runValidation();
      toast(`已导入「${layout.name || file.name}」：请查看校验结果，通过后点“保存布局”`, 'ok');
    } catch (err) {
      toast(`导入失败：${err.message}`, 'err');
    } finally {
      e.target.value = '';
    }
  };
  reader.readAsText(file, 'utf-8');
});

// ---------------- 物理键盘（不劫持编辑框） ----------------
function isFormTarget(t) {
  return t && (t.tagName === 'INPUT' || t.tagName === 'TEXTAREA' || t.tagName === 'SELECT' || t.isContentEditable);
}

document.addEventListener('keydown', (e) => {
  if (isFormTarget(e.target)) return;
  if (e.code === 'ShiftLeft' || e.code === 'ShiftRight') {
    physicalShift = true;
    updateKeyboardState();
    return;
  }
  if (pickingEdgeId) {
    if (e.code && e.code !== 'Escape') {
      e.preventDefault();
      assignPickedKey(e.code);
    } else if (e.code === 'Escape') {
      pickingEdgeId = null;
      renderEdges();
    }
    return;
  }
  const knownCode = e.code === 'Escape' || e.code === 'Backspace' || e.code === 'Enter' ||
    KEY_ROWS.some((r) => r.keys.some((k) => k.code === e.code));
  if (!knownCode) return;
  e.preventDefault();
  if (e.code === 'Escape') {
    flashCap('Escape');
    handleResult(session.press({ code: 'Escape' }));
  } else if (e.code === 'Backspace') {
    flashCap('Backspace'); // 控制行按钮没有 data-code，flashCap 会安全跳过
    handleResult(session.press({ code: 'Backspace' }));
  } else {
    const shift = e.shiftKey || physicalShift || shiftLatch || session.layer === 'shift';
    flashCap(e.code);
    handleResult(session.press({ code: e.code, shift }));
  }
});

document.addEventListener('keyup', (e) => {
  if (e.code === 'ShiftLeft' || e.code === 'ShiftRight') {
    physicalShift = false;
    updateKeyboardState();
  }
});

// 点击普通按钮后让它失焦，避免空格/回车重复触发按钮而不是模拟键盘。
document.addEventListener('click', (e) => {
  const btn = e.target.closest('button');
  if (btn && !btn.classList.contains('keycap')) btn.blur();
}, true);

// ---------------- 启动 ----------------
function renderAll() {
  renderMeta();
  renderStates();
  renderEdges();
  renderKeyboard();
  renderOutput();
  renderPreview();
  renderTrace();
}

// 键盘容器的事件委托只注册一次（容器本身在重渲染中不被替换）。
keyboardEl.addEventListener('pointerdown', (e) => {
  if (e.target.closest('.keycap')) e.preventDefault();
});
keyboardEl.addEventListener('click', onKeyboardClick);

renderAll();
checkHealth();
runValidation();
