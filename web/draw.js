import { PenEngine, ConfigStore, DEFAULT_PROFILES, SAMPLE_DEVICES } from './core.js';
import { runSimulatedStroke } from './simulate.js';

const LS_KEY = 'penapp.strokes';

const store = new ConfigStore();
const engine = new PenEngine({
  getProfile: id => store.publishedConfig(id) ?? DEFAULT_PROFILES[id],
  deviceId: 'pen-a',
});

const $ = id => document.getElementById(id);
const canvas = $('pad');
const ctx = canvas.getContext('2d');
let lastPos = null;

async function boot() {
  let devices = SAMPLE_DEVICES;
  try {
    devices = await store.listDevices();
    for (const id of devices) await store.load(id);
    $('notice').textContent = '已连接配置服务。';
  } catch {
    $('notice').textContent = '配置服务不可达，使用内置默认配置（版本1）。';
  }
  const sel = $('device');
  for (const id of devices) {
    const opt = document.createElement('option');
    opt.value = opt.textContent = id;
    sel.appendChild(opt);
  }
  sel.value = engine.deviceId;
  sel.addEventListener('change', () => {
    // 切换当前设备只影响下一笔，进行中的笔保持已固定的配置
    engine.setDevice(sel.value);
  });
  refreshHistory();
}

function pos(e) {
  const r = canvas.getBoundingClientRect();
  return { x: e.clientX - r.left, y: e.clientY - r.top };
}

function updateStatus(rec) {
  if (!rec) return;
  $('raw').textContent = rec.raw.toFixed(3);
  $('mapped').textContent = rec.mapped.toFixed(3);
  $('contact').textContent = rec.contact ? '接触' : '悬空';
  $('version').textContent = 'v' + rec.version;
}

function drawSegment(to, rec) {
  if (!lastPos) return;
  ctx.strokeStyle = rec.contact ? '#111' : '#bbb';
  ctx.lineWidth = 1 + 11 * rec.mapped;
  ctx.lineCap = 'round';
  ctx.beginPath();
  ctx.moveTo(lastPos.x, lastPos.y);
  ctx.lineTo(to.x, to.y);
  ctx.stroke();
}

canvas.addEventListener('pointerdown', e => {
  e.preventDefault();
  canvas.setPointerCapture(e.pointerId);
  lastPos = pos(e);
  updateStatus(engine.pointerDown(e.pressure));
});
canvas.addEventListener('pointermove', e => {
  if (!engine.active) return;
  const p = pos(e);
  const rec = engine.pointerMove(e.pressure);
  drawSegment(p, rec);
  lastPos = p;
  updateStatus(rec);
});
canvas.addEventListener('pointerup', e => {
  const stroke = engine.pointerUp(e.pressure);
  lastPos = null;
  if (stroke) {
    persistStroke(stroke);
    refreshHistory();
  }
});
canvas.addEventListener('pointercancel', () => {
  const discarded = engine.pointerCancel();
  lastPos = null;
  if (discarded) $('notice').textContent = `一笔已取消（设备 ${discarded.deviceId}，不计入完整笔历史）。`;
});

function persistStroke(stroke) {
  const all = JSON.parse(localStorage.getItem(LS_KEY) || '[]');
  all.push({
    deviceId: stroke.deviceId,
    version: stroke.version,
    curve: stroke.curve,
    press: stroke.press,
    release: stroke.release,
    samples: stroke.samples.map(s => s.raw),
  });
  localStorage.setItem(LS_KEY, JSON.stringify(all));
}

function refreshHistory() {
  const ul = $('history');
  ul.innerHTML = '';
  engine.history.forEach((s, i) => {
    const li = document.createElement('li');
    li.textContent = `第${i + 1}笔 设备=${s.deviceId} 配置版本=v${s.version} 样本数=${s.samples.length}`;
    ul.appendChild(li);
  });
}

$('sim').addEventListener('click', () => runSimulatedStroke(canvas));
$('sim-cancel').addEventListener('click', () => runSimulatedStroke(canvas, { cancel: true }));
$('clear').addEventListener('click', () => {
  ctx.clearRect(0, 0, canvas.width, canvas.height);
  engine.history.length = 0;
  localStorage.removeItem(LS_KEY);
  refreshHistory();
});

boot();
