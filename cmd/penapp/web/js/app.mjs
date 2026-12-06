// Native-browser front end. No framework, no vendor SDK, no image/smoothing
// library: SVG for the curve editor, Pointer Events for pen input, fetch for
// the Go configuration API.

import { validateCurve, mapValue, identityCurve, cloneCurve, clamp01 } from './curve.mjs';
import { validateThresholds } from './contact.mjs';
import { StrokeManager, CompletedStrokeHistory } from './stroke.mjs';
import { replay } from './replay.mjs';
import { ConfigApi } from './api.mjs';

const SVG_SIZE = 300;
const $ = (id) => document.getElementById(id);

const api = new ConfigApi();
const manager = new StrokeManager(new CompletedStrokeHistory());
const state = {
  devices: [],
  currentDevice: '',
  published: null, // currently published config snapshot for currentDevice
  draftCurve: identityCurve(),
  draftPress: 0.2,
  draftRelease: 0.1,
  selectedPoint: null,
};

const DEFAULT_THRESHOLDS = { press: 0.2, release: 0.1 };
// Device ids created locally but not yet published are not in the server list.
const localDevices = new Set();

/* ---------------- device selection ---------------- */

async function refreshDeviceList(selectId) {
  const { devices } = await api.listDevices();
  state.devices = [...new Set([...devices, ...localDevices])].sort();
  const select = $('device-select');
  select.innerHTML = '';
  for (const id of state.devices) {
    const opt = document.createElement('option');
    opt.value = id;
    opt.textContent = id;
    select.appendChild(opt);
  }
  if (state.devices.length === 0) {
    const opt = document.createElement('option');
    opt.value = '';
    opt.textContent = '（尚无已保存设备，请先添加并发布）';
    select.appendChild(opt);
  }
  if (selectId) select.value = selectId;
  state.currentDevice = select.value;
  await loadCurrentDevice();
}

async function loadCurrentDevice() {
  state.published = null;
  if (state.currentDevice) {
    try {
      const cfg = await api.latest(state.currentDevice);
      state.published = cfg;
      api.observe(cfg);
      state.draftCurve = cloneCurve(cfg.curve);
      state.draftPress = cfg.press;
      state.draftRelease = cfg.release;
    } catch {
      // New device, nothing published yet: offer a valid default draft.
      state.draftCurve = identityCurve();
      state.draftPress = DEFAULT_THRESHOLDS.press;
      state.draftRelease = DEFAULT_THRESHOLDS.release;
    }
  } else {
    state.draftCurve = identityCurve();
    state.draftPress = DEFAULT_THRESHOLDS.press;
    state.draftRelease = DEFAULT_THRESHOLDS.release;
  }
  state.selectedPoint = null;
  syncThresholdInputs();
  renderEditor();
  renderPublishedMeta();
  renderHistory();
}

function renderPublishedMeta() {
  $('published-version').textContent = state.published ? `v${state.published.version}` : '未发布';
}

/* ---------------- curve editor (SVG, pointer-driven) ---------------- */

function toXY(point) {
  return { x: point.in * SVG_SIZE, y: SVG_SIZE - point.out * SVG_SIZE };
}
function toPoint(xy) {
  return { in: clamp01(xy.x / SVG_SIZE), out: clamp01(1 - xy.y / SVG_SIZE) };
}

function renderEditor() {
  const svg = $('curve-svg');
  svg.innerHTML = '';
  const ns = 'http://www.w3.org/2000/svg';

  const polyline = document.createElementNS(ns, 'polyline');
  const check = validateCurve(state.draftCurve);
  polyline.setAttribute('class', check.ok ? 'curve-line' : 'draft-line');
  polyline.setAttribute('points', state.draftCurve.map((p) => {
    const { x, y } = toXY(p);
    return `${x},${y}`;
  }).join(' '));
  svg.appendChild(polyline);

  state.draftCurve.forEach((p, i) => {
    const { x, y } = toXY(p);
    const circle = document.createElementNS(ns, 'circle');
    circle.setAttribute('cx', x);
    circle.setAttribute('cy', y);
    circle.setAttribute('r', 7);
    const fixed = i === 0 || i === state.draftCurve.length - 1;
    circle.setAttribute('class',
      `point${fixed ? ' fixed' : ''}${state.selectedPoint === i ? ' selected' : ''}`);
    circle.dataset.index = i;
    if (!fixed) {
      circle.addEventListener('pointerdown', startDrag(i));
    }
    svg.appendChild(circle);
  });

  renderPointsTable();
  renderValidation();
}

function renderPointsTable() {
  const tbody = $('points-table').querySelector('tbody');
  tbody.innerHTML = '';
  state.draftCurve.forEach((p, i) => {
    const tr = document.createElement('tr');
    tr.innerHTML = `<td>${i + 1}${i === 0 || i === state.draftCurve.length - 1 ? '（固定）' : ''}</td>`;
    for (const key of ['in', 'out']) {
      const td = document.createElement('td');
      const input = document.createElement('input');
      input.type = 'number';
      input.min = '0';
      input.max = '1';
      input.step = '0.01';
      input.value = p[key];
      input.style.minWidth = '80px';
      input.disabled = i === 0 || i === state.draftCurve.length - 1;
      input.addEventListener('change', () => {
        // Invalid numeric edits are kept in the draft, never auto-published.
        state.draftCurve[i][key] = clamp01(Number(input.value));
        renderEditor();
      });
      td.appendChild(input);
      tr.appendChild(td);
    }
    tbody.appendChild(tr);
  });
}

function renderValidation() {
  const curveCheck = validateCurve(state.draftCurve);
  const thresholdCheck = validateThresholds(state.draftPress, state.draftRelease);
  const ul = $('curve-errors');
  ul.innerHTML = '';
  for (const msg of curveCheck.errors) {
    const li = document.createElement('li');
    li.textContent = msg;
    ul.appendChild(li);
  }
  const tUl = $('threshold-errors');
  tUl.innerHTML = '';
  for (const msg of thresholdCheck.errors) {
    const li = document.createElement('li');
    li.textContent = msg;
    tUl.appendChild(li);
  }
  $('curve-ok').classList.toggle('hidden', !curveCheck.ok);
  // Only a fully valid draft for a concrete device can be published; an
  // invalid drag stays a draft and no half curve is ever sent.
  $('save-btn').disabled = !(state.currentDevice && curveCheck.ok && thresholdCheck.ok);
}

function startDrag(index) {
  return (event) => {
    event.preventDefault();
    const svg = $('curve-svg');
    svg.setPointerCapture(event.pointerId);
    state.selectedPoint = index;
    renderEditor();
    const move = (ev) => {
      const rect = svg.getBoundingClientRect();
      const xy = {
        x: ((ev.clientX - rect.left) / rect.width) * SVG_SIZE,
        y: ((ev.clientY - rect.top) / rect.height) * SVG_SIZE,
      };
      // Even if this produces non-increasing input / decreasing output, the
      // drag is retained in the draft and validation blocks publication.
      state.draftCurve[index] = toPoint(xy);
      renderEditor();
    };
    const up = () => {
      svg.removeEventListener('pointermove', move);
      svg.removeEventListener('pointerup', up);
      svg.removeEventListener('pointercancel', up);
    };
    svg.addEventListener('pointermove', move);
    svg.addEventListener('pointerup', up);
    svg.addEventListener('pointercancel', up);
  };
}

function syncThresholdInputs() {
  $('press-input').value = state.draftPress;
  $('release-input').value = state.draftRelease;
}

/* ---------------- publishing ---------------- */

async function publish() {
  const status = $('save-status');
  status.className = 'status';
  status.textContent = '发布中…';
  const payload = {
    curve: state.draftCurve,
    press: state.draftPress,
    release: state.draftRelease,
    expectedVersion: state.published ? state.published.version : 0,
  };
  try {
    const result = await api.save(state.currentDevice, payload);
    if (result.status === 'stale') {
      status.className = 'status err';
      status.textContent = `旧回复（v${result.config.version}）晚到，已忽略，未覆盖新配置`;
      return;
    }
    if (result.status === 'conflict') {
      status.className = 'status err';
      status.textContent = '发布冲突：已有新版本，草稿已恢复为服务端最新配置';
      await loadCurrentDevice();
      return;
    }
    state.published = result.config;
    state.draftCurve = cloneCurve(result.config.curve);
    state.draftPress = result.config.press;
    state.draftRelease = result.config.release;
    syncThresholdInputs();
    renderEditor();
    renderPublishedMeta();
    status.className = 'status ok';
    status.textContent = `已发布 v${result.config.version}；进行中的笔划仍用旧版本，下一笔起生效`;
    await refreshDeviceList(state.currentDevice);
  } catch (err) {
    status.className = 'status err';
    status.textContent = `发布被拒绝：${err.message}（草稿保留，未发布半条曲线）`;
  }
}

/* ---------------- pad: real Pointer Events ---------------- */

const padPaths = new Map(); // pointerId -> {svgNS elements, lastXY}

function padSnapshot() {
  // The snapshot is taken HERE, at pointer-down. Later saves or device
  // switches replace state.published but never this frozen object.
  if (!state.published) {
    throw new Error('当前设备还没有已发布配置，请先在设置页发布');
  }
  return structuredClone(state.published);
}

function onPointerDown(event) {
  if (event.pointerType === 'mouse' && event.button !== 0) return;
  let snapshot;
  try {
    snapshot = padSnapshot();
  } catch (err) {
    $('save-status').className = 'status err';
    $('save-status').textContent = err.message;
    return;
  }
  event.currentTarget.setPointerCapture(event.pointerId);
  const stroke = manager.begin(event.pointerId, snapshot);
  const row = stroke.addSample(event.pressure ?? 0, 0);
  startPadPath(event.pointerId, event, row);
  updateReadouts(row, event.pointerId);
  document.querySelector('.pad-placeholder')?.remove();
}

function startPadPath(pointerId, event, row) {
  const svg = $('pad-svg');
  const ns = 'http://www.w3.org/2000/svg';
  const rect = svg.getBoundingClientRect();
  const x = event.clientX - rect.left;
  const y = event.clientY - rect.top;
  const line = document.createElementNS(ns, 'line');
  line.setAttribute('x1', x);
  line.setAttribute('y1', y);
  line.setAttribute('x2', x);
  line.setAttribute('y2', y);
  line.setAttribute('stroke', '#1f2937');
  // Width follows the MAPPED pressure; no smoothing filter is involved.
  line.setAttribute('stroke-width', 1 + row.mapped * 8);
  svg.appendChild(line);
  padPaths.set(pointerId, { last: { x, y }, line });
}

function onPointerMove(event) {
  if (!padPaths.has(event.pointerId)) return;
  const stroke = manager.active.get(event.pointerId);
  const row = stroke.addSample(event.pressure ?? 0, stroke.samples.length);
  const svg = $('pad-svg');
  const ns = 'http://www.w3.org/2000/svg';
  const rect = svg.getBoundingClientRect();
  const x = event.clientX - rect.left;
  const y = event.clientY - rect.top;
  const track = padPaths.get(event.pointerId);
  const seg = document.createElementNS(ns, 'line');
  seg.setAttribute('x1', track.last.x);
  seg.setAttribute('y1', track.last.y);
  seg.setAttribute('x2', x);
  seg.setAttribute('y2', y);
  seg.setAttribute('stroke', '#1f2937');
  seg.setAttribute('stroke-width', 1 + row.mapped * 8);
  svg.appendChild(seg);
  track.last = { x, y };
  updateReadouts(row, event.pointerId);
}

function onPointerUp(event, reason) {
  if (!padPaths.has(event.pointerId)) return;
  manager.end(event.pointerId, reason);
  padPaths.delete(event.pointerId);
  $('ro-pointer').textContent = '—';
  renderHistory();
}

function updateReadouts(row, pointerId) {
  $('ro-raw').textContent = row.raw.toFixed(4);
  $('ro-mapped').textContent = row.mapped.toFixed(4);
  $('ro-contact').textContent = String(row.contact);
  $('ro-version').textContent = `v${row.version}（${row.deviceId}）`;
  $('ro-pointer').textContent = String(pointerId);
}

function renderHistory() {
  const ul = $('stroke-history');
  ul.innerHTML = '';
  for (const stroke of manager.history.list()) {
    const li = document.createElement('li');
    li.textContent = `设备 ${stroke.deviceId} · 配置 v${stroke.config.version} · 样本 ${stroke.samples.length} 个 · 接触样本 ${stroke.samples.filter((r) => r.contact).length} 个`;
    ul.appendChild(li);
  }
}

/* ---------------- sample replay panel ---------------- */

function runReplay() {
  const tbody = $('replay-table').querySelector('tbody');
  tbody.innerHTML = '';
  if (!state.published) {
    const tr = document.createElement('tr');
    tr.innerHTML = '<td colspan="5">当前设备尚无已发布配置，无法回放</td>';
    tbody.appendChild(tr);
    return;
  }
  const samples = $('replay-input').value.split(',').map((s) => Number(s.trim())).filter(Number.isFinite);
  for (const row of replay(state.published, samples)) {
    const tr = document.createElement('tr');
    tr.innerHTML = `<td>${row.t}</td><td>${row.raw}</td><td>${row.mapped.toFixed(4)}</td><td>${row.contact}</td><td>v${row.version}</td>`;
    tbody.appendChild(tr);
  }
}

/* ---------------- wiring ---------------- */

function wire() {
  $('device-select').addEventListener('change', async (e) => {
    state.currentDevice = e.target.value;
    // Active strokes keep their frozen snapshots; only the editor switches.
    await loadCurrentDevice();
  });
  $('add-device').addEventListener('click', async () => {
    const id = $('new-device').value.trim();
    if (!id) return;
    if (state.devices.includes(id) || localDevices.has(id)) {
      $('save-status').className = 'status err';
      $('save-status').textContent = '设备 ID 已存在';
      return;
    }
    localDevices.add(id);
    await refreshDeviceList(id);
    $('new-device').value = '';
  });
  $('add-point').addEventListener('click', () => {
    const next = [];
    for (let i = 0; i < state.draftCurve.length - 1; i += 1) {
      next.push(state.draftCurve[i]);
      const a = state.draftCurve[i];
      const b = state.draftCurve[i + 1];
      next.push({ in: (a.in + b.in) / 2, out: (a.out + b.out) / 2 });
    }
    next.push(state.draftCurve[state.draftCurve.length - 1]);
    state.draftCurve = next;
    renderEditor();
  });
  $('remove-point').addEventListener('click', () => {
    if (state.selectedPoint === null || state.selectedPoint === 0
      || state.selectedPoint === state.draftCurve.length - 1) return;
    state.draftCurve.splice(state.selectedPoint, 1);
    state.selectedPoint = null;
    renderEditor();
  });
  $('reset-draft').addEventListener('click', () => loadCurrentDevice());
  $('press-input').addEventListener('input', (e) => {
    state.draftPress = Number(e.target.value);
    renderValidation();
  });
  $('release-input').addEventListener('input', (e) => {
    state.draftRelease = Number(e.target.value);
    renderValidation();
  });
  $('save-btn').addEventListener('click', publish);

  const pad = $('pad');
  pad.addEventListener('pointerdown', onPointerDown);
  pad.addEventListener('pointermove', onPointerMove);
  pad.addEventListener('pointerup', (e) => onPointerUp(e, 'up'));
  pad.addEventListener('pointercancel', (e) => onPointerUp(e, 'cancel'));
  $('clear-pad').addEventListener('click', () => {
    // Only remove the drawn pixels; active strokes keep their lifecycle so
    // their eventual pointerup/pointercancel still reaches the manager.
    $('pad-svg').innerHTML = '';
  });
  $('replay-btn').addEventListener('click', runReplay);
}

async function init() {
  wire();
  await refreshDeviceList();
}

init();
