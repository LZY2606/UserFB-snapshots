import {
  ConfigStore, DEFAULT_PROFILES, SAMPLE_DEVICES,
  validateCurve, validateThresholds, mapCurve, createContactTracker,
} from './core.js';

const LS_KEY = 'penapp.strokes';
const SIZE = 340, PAD = 34;

const store = new ConfigStore();
let deviceId = 'pen-a';
let published = null; // 已发布配置
let draft = null;     // 草稿：非法拖动也保留，只有保存时才校验发布
let selected = -1;    // 选中的控制点下标

const $ = id => document.getElementById(id);
const editor = $('editor');
const ectx = editor.getContext('2d');

async function boot() {
  let devices = SAMPLE_DEVICES;
  try {
    devices = await store.listDevices();
    for (const id of devices) await store.load(id);
    $('msg').textContent = '已连接配置服务。';
  } catch {
    $('msg').textContent = '配置服务不可达，编辑基于内置默认配置，保存将失败。';
  }
  const sel = $('device');
  for (const id of devices) {
    const opt = document.createElement('option');
    opt.value = opt.textContent = id;
    sel.appendChild(opt);
  }
  sel.addEventListener('change', () => selectDevice(sel.value));
  selectDevice(devices[0]);
  refreshStrokeList();
}

function selectDevice(id) {
  deviceId = id;
  $('device').value = id;
  published = store.publishedConfig(id) ?? DEFAULT_PROFILES[id];
  draft = { curve: published.curve.map(p => [...p]), press: published.press, release: published.release };
  selected = -1;
  syncInputs();
  render();
}

function syncInputs() {
  $('press').value = draft.press;
  $('release').value = draft.release;
  $('published').textContent = `已发布：v${published.version}（press=${published.press} release=${published.release}）`;
}

const toPx = ([x, y]) => [PAD + x * (SIZE - 2 * PAD), SIZE - PAD - y * (SIZE - 2 * PAD)];
const toCurve = ([px, py]) => [
  Math.min(1, Math.max(0, (px - PAD) / (SIZE - 2 * PAD))),
  Math.min(1, Math.max(0, (SIZE - PAD - py) / (SIZE - 2 * PAD))),
];

function render() {
  ectx.clearRect(0, 0, SIZE, SIZE);
  ectx.strokeStyle = '#ddd';
  for (let i = 0; i <= 4; i++) {
    const v = PAD + (i / 4) * (SIZE - 2 * PAD);
    ectx.beginPath(); ectx.moveTo(v, PAD); ectx.lineTo(v, SIZE - PAD); ectx.stroke();
    ectx.beginPath(); ectx.moveTo(PAD, v); ectx.lineTo(SIZE - PAD, v); ectx.stroke();
  }
  // 已发布曲线（灰）作参照
  drawCurve(published.curve, '#bbb');
  // 草稿曲线：合法蓝色，非法红色（草稿保留，不发布）
  const v = validateCurve(draft.curve);
  drawCurve(draft.curve, v.ok ? '#06c' : '#d33');
  draft.curve.forEach((p, i) => {
    const [px, py] = toPx(p);
    ectx.beginPath();
    const endpoint = i === 0 || i === draft.curve.length - 1;
    ectx.arc(px, py, i === selected ? 8 : 6, 0, Math.PI * 2);
    ectx.fillStyle = endpoint ? '#666' : (i === selected ? '#f80' : '#06c');
    ectx.fill();
  });
  const t = validateThresholds(draft.press, draft.release);
  const errs = [...v.errors, ...t.errors];
  $('draft-state').textContent = errs.length ? '草稿非法（保留未发布）：' + errs.join('；') : '草稿合法，可保存。';
  $('draft-state').style.color = errs.length ? '#d33' : '#080';
}

function drawCurve(curve, color) {
  ectx.strokeStyle = color;
  ectx.lineWidth = 2;
  ectx.beginPath();
  curve.forEach((p, i) => {
    const [px, py] = toPx(p);
    i ? ectx.lineTo(px, py) : ectx.moveTo(px, py);
  });
  ectx.stroke();
}

// 端点固定 (0,0)/(1,1)，只有内部点可拖动
const draggable = i => i > 0 && i < draft.curve.length - 1;

editor.addEventListener('pointerdown', e => {
  const r = editor.getBoundingClientRect();
  const mx = e.clientX - r.left, my = e.clientY - r.top;
  selected = -1;
  draft.curve.forEach((p, i) => {
    if (!draggable(i)) return;
    const [px, py] = toPx(p);
    if (Math.hypot(px - mx, py - my) < 12) selected = i;
  });
  if (selected >= 0) editor.setPointerCapture(e.pointerId);
  render();
});
editor.addEventListener('pointermove', e => {
  if (selected < 0) return;
  const r = editor.getBoundingClientRect();
  // 非法拖动（如越过相邻点、压低端点）保留为草稿，不发布半条曲线
  draft.curve[selected] = toCurve([e.clientX - r.left, e.clientY - r.top]);
  render();
});
editor.addEventListener('pointerup', () => render());

$('add').addEventListener('click', () => {
  let best = 0, gap = 0;
  for (let i = 1; i < draft.curve.length; i++) {
    const g = draft.curve[i][0] - draft.curve[i - 1][0];
    if (g > gap) { gap = g; best = i; }
  }
  const [x0, y0] = draft.curve[best - 1], [x1, y1] = draft.curve[best];
  draft.curve.splice(best, 0, [(x0 + x1) / 2, (y0 + y1) / 2]);
  selected = best;
  render();
});
$('remove').addEventListener('click', () => {
  if (draggable(selected)) {
    draft.curve.splice(selected, 1);
    selected = -1;
    render();
  }
});
$('revert').addEventListener('click', () => {
  draft = { curve: published.curve.map(p => [...p]), press: published.press, release: published.release };
  selected = -1;
  syncInputs();
  render();
});

$('press').addEventListener('input', () => { draft.press = parseFloat($('press').value); render(); });
$('release').addEventListener('input', () => { draft.release = parseFloat($('release').value); render(); });

$('save').addEventListener('click', async () => {
  const errs = [...validateCurve(draft.curve).errors, ...validateThresholds(draft.press, draft.release).errors];
  if (errs.length) {
    $('msg').textContent = '未发布：' + errs.join('；');
    return; // 不发布半条曲线
  }
  try {
    await store.publish(deviceId, { curve: draft.curve, press: draft.press, release: draft.release });
    // 保存回复可能乱序：以本地已发布的最高版本为准
    published = store.publishedConfig(deviceId);
    draft = { curve: published.curve.map(p => [...p]), press: published.press, release: published.release };
    selected = -1;
    syncInputs();
    render();
    $('msg').textContent = `已保存并发布 v${published.version}，下一笔生效。`;
  } catch (err) {
    $('msg').textContent = String(err.message || err);
  }
});

// ---- 逐样本数值回放 ----
// 回放使用笔划按下时固定的曲线与阈值版本，重算每个样本的映射压力与接触状态。
let strokes = [];
let replayIdx = 0;

function refreshStrokeList() {
  strokes = JSON.parse(localStorage.getItem(LS_KEY) || '[]');
  const sel = $('stroke');
  sel.innerHTML = '';
  strokes.forEach((s, i) => {
    const opt = document.createElement('option');
    opt.value = i;
    opt.textContent = `#${i + 1} 设备=${s.deviceId} v${s.version} ${s.samples.length}样本`;
    sel.appendChild(opt);
  });
  replayIdx = 0;
  renderReplay();
}

function renderReplay() {
  const s = strokes[Number($('stroke').value)];
  if (!s) {
    $('replay').textContent = '暂无完整笔迹：先在手写板页画一笔（取消的笔不计入）。';
    return;
  }
  replayIdx = Math.min(replayIdx, s.samples.length - 1);
  $('pos').max = s.samples.length - 1;
  $('pos').value = replayIdx;
  const tracker = createContactTracker(s.press, s.release);
  let rec = null;
  for (let i = 0; i <= replayIdx; i++) {
    const raw = s.samples[i];
    rec = { raw, mapped: mapCurve(s.curve, raw), contact: tracker.update(raw) };
  }
  $('replay').textContent =
    `样本 ${replayIdx + 1}/${s.samples.length}　原始压力=${rec.raw.toFixed(3)}　` +
    `映射压力=${rec.mapped.toFixed(3)}　接触状态=${rec.contact ? '接触' : '悬空'}　配置版本=v${s.version}`;
}

$('refresh-strokes').addEventListener('click', refreshStrokeList);
$('stroke').addEventListener('change', () => { replayIdx = 0; renderReplay(); });
$('pos').addEventListener('input', () => { replayIdx = Number($('pos').value); renderReplay(); });
$('prev').addEventListener('click', () => { replayIdx = Math.max(0, replayIdx - 1); renderReplay(); });
$('next').addEventListener('click', () => { replayIdx += 1; renderReplay(); });

boot();
