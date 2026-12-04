// 浏览器入口接线冒烟测试（无需真实浏览器）：
// 用最小 DOM/fetch 桩导入真实的 web/app.js，驱动重放按钮与鼠标双指模拟器，
// 捕获接线/运行时错误。官方检查入口仍是 task_support/run-checks.mjs。
// 运行：node test/smoke-app.mjs
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { GestureArbiter } from '../web/gesture/arbiter.js';
import { runScript } from '../web/gesture/script.js';

const here = path.dirname(fileURLToPath(import.meta.url));
const webDir = path.join(here, '..', 'web');
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let failures = 0;
function check(cond, msg) {
  if (!cond) { failures += 1; console.error('SMOKE FAIL:', msg); }
  else console.log('  ok -', msg);
}

process.on('uncaughtException', (err) => { console.error('UNCAUGHT', err); process.exit(1); });
process.on('unhandledRejection', (err) => { console.error('UNHANDLED', err); process.exit(1); });

// ---- 最小 DOM 桩 ----
class ClassList {
  constructor(el) { this.el = el; this.set = new Set(); }
  add(...n) { n.forEach((x) => this.set.add(x)); this.el.className = [...this.set].join(' '); }
  remove(...n) { n.forEach((x) => this.set.delete(x)); this.el.className = [...this.set].join(' '); }
  contains(n) { return this.set.has(n); }
}
class El {
  constructor(tag = 'div') {
    this.tagName = tag;
    this.listeners = new Map();
    this.style = {};
    this.dataset = {};
    this.classList = new ClassList(this);
    this.attrs = {};
    this._html = '';
    this.textContent = '';
    this.value = '';
    this.checked = false;
    this.className = '';
    this.scrollTop = 0;
  }
  set innerHTML(v) { this._html = String(v); }
  get innerHTML() { return this._html; }
  setAttribute(k, v) { this.attrs[k] = String(v); if (k === 'id') this.id = v; }
  getAttribute(k) { return this.attrs[k] ?? null; }
  addEventListener(t, fn) { if (!this.listeners.has(t)) this.listeners.set(t, new Set()); this.listeners.get(t).add(fn); }
  removeEventListener() {}
  dispatchEvent(ev) { for (const fn of this.listeners.get(ev.type) || []) fn(ev); return true; }
  querySelector() { return null; }
  querySelectorAll() { return []; }
  closest() { return null; }
  scrollIntoView() {}
}

const html = await readFile(path.join(webDir, 'index.html'), 'utf8');
const byId = new Map();
for (const m of html.matchAll(/id="([A-Za-z0-9-]+)"/g)) {
  const el = new El('div');
  el.id = m[1];
  byId.set(m[1], el);
}
byId.get('syncDom').checked = true; // 让重放同时走 dispatchSyntheticPointer 分支

const cardEls = new Map();
function cardEl(id, zone = 'canvas-card') {
  if (!cardEls.has(id)) {
    const el = new El('article');
    el.dataset.cardId = id;
    el.dataset.zone = zone;
    el.attrs['data-card-id'] = id;
    el.attrs['data-zone'] = zone;
    el.closest = (sel) => {
      if (sel.includes('data-zone')) return el;
      if (sel.includes('data-card-id')) return el;
      return null;
    };
    cardEls.set(id, el);
  }
  return cardEls.get(id);
}

const docListeners = new Map();
const doc = {
  addEventListener(t, fn) { if (!docListeners.has(t)) docListeners.set(t, new Set()); docListeners.get(t).add(fn); },
  removeEventListener() {},
  querySelector(sel) {
    if (typeof sel === 'string' && sel.startsWith('#')) return byId.get(sel.slice(1)) || new El();
    const m = sel.match(/\[data-card-id="([^"]+)"\]/);
    if (m) return cardEl(m[1]);
    if (sel === '[data-zone]') return byId.get('canvasViewport');
    return new El();
  },
  querySelectorAll(sel) {
    if (sel === '[data-card-id]') return [...cardEls.values()];
    return [];
  },
};
const winListeners = new Map();
const win = {
  addEventListener(t, fn) { if (!winListeners.has(t)) winListeners.set(t, new Set()); winListeners.get(t).add(fn); },
  removeEventListener() {},
};
globalThis.document = doc;
globalThis.window = win;
globalThis.CSS = { escape: (s) => String(s).replace(/[^a-zA-Z0-9_-]/g, '\\$&') };
globalThis.PointerEvent = class PointerEventShim {
  constructor(type, init = {}) { this.type = type; Object.assign(this, init); }
};

// ---- fetch 桩：配置/脚本库/脚本详情/Go 重放（重放结果用真实 JS 核心生成） ----
const summaries = [
  { id: 'normal-tie', name: 'normal', caseRef: 'normal', stepsCount: 4, builtin: true },
  { id: 'counterexample-after-win', name: 'counter', caseRef: 'counterexample', stepsCount: 8, builtin: true },
  { id: 'recovery-cancel', name: 'recovery', caseRef: 'recovery', stepsCount: 3, builtin: true },
  { id: 'pinch-before-win', name: 'pinch', caseRef: 'pinch', stepsCount: 7, builtin: true },
  { id: 'cancel-after-win-rollback', name: 'rollback', caseRef: 'recovery-rollback', stepsCount: 4, builtin: true },
];
globalThis.fetch = async (url) => {
  const u = String(url);
  const json = (body) => ({ ok: true, status: 200, async json() { return body; } });
  if (u.endsWith('/api/config')) {
    return json({ threshold: 6, pinchThreshold: 6, tieBreak: 'vertical', allowSecondBeforeWin: true });
  }
  if (u.includes('/api/replay')) {
    const sc = JSON.parse(await readFile(path.join(webDir, 'scripts', 'normal-tie.json'), 'utf8'));
    const arb = new GestureArbiter({ config: sc.config });
    runScript(arb, sc);
    return json({ steps: arb.records, winner: 'sidebar-scroll', cancelCount: 1, captureAcquired: 1, captureReleased: 1 });
  }
  const detail = u.match(/\/api\/scripts\/([^?]+)$/);
  if (detail) {
    const sc = JSON.parse(await readFile(path.join(webDir, 'scripts', `${detail[1]}.json`), 'utf8'));
    return json(sc);
  }
  if (u.endsWith('/api/scripts')) return json({ scripts: summaries });
  return json({});
};

// ---- 导入真实 app.js（顶层构建界面、接线、自动加载 normal 并播放） ----
await import(pathToFileURL(path.join(webDir, 'app.js')).href);
await sleep(1400); // 等待 loadLibrary + 自动播放（4 步 × 200ms）

const traceHtml = () => byId.get('traceBody')._html;
check(traceHtml().includes('侧栏滚动'), '自动播放 normal：轨迹表出现胜者（中文标签）');
check(traceHtml().includes('card-drag'), '自动播放 normal：轨迹表出现被取消候选 card-drag');
check(traceHtml().includes('card-drag:lost'), '自动播放 normal：出现 drag:lost 取消徽章');
check(byId.get('replaySummary')._html.includes('侧栏滚动'), '重放摘要渲染最终胜者中文标签');

function click(id) {
  const el = byId.get(id);
  const fns = [...(el.listeners.get('click') || [])];
  assert.ok(fns.length > 0, `按钮 #${id} 已注册 click 监听`);
  for (const fn of fns) fn({});
}

// 重置后单步三次：down -> 阈值内? normal 第二步即 6/6 裁决
click('resetReplayBtn');
await sleep(50);
click('stepBtn'); // 第 1 步 pointerdown
check(traceHtml().includes('按下'), '单步 1：渲染 pointerdown 事件');
click('stepBtn'); // 第 2 步 (6,6) 裁决
check(traceHtml().includes('row-win-step') || traceHtml().includes('winner-tag'), '单步 2：裁决行渲染胜者');
check(traceHtml().includes('card-drag:lost'), '单步 2：drag 落败取消一次');
click('stepBtn'); // 第 3 步 scroll 继续移动
check(byId.get('replaySummary')._html.includes('取消次数'), '摘要显示取消次数字段');

// Go 服务端重放按钮路径
click('goReplayBtn');
await sleep(100);
check(byId.get('replaySource').textContent.includes('Go 服务端'), 'Go 重放来源徽标切换');
check(traceHtml().includes('侧栏滚动'), 'Go 轨迹渲染到同一张表');

// 鼠标双指模拟器：开启开关 -> 在 canvas-1 上按下并横向移动
const toggle = byId.get('companionToggle');
toggle.checked = true;
for (const fn of toggle.listeners.get('change') || []) fn({});
check(byId.get('toast').textContent.includes('双指模式'), '开启双指模式出现提示');

const canvas1 = cardEl('canvas-1');
const docHandlers = docListeners.get('pointerdown');
assert.ok(docHandlers && docHandlers.size >= 1, 'document 上有 pointerdown 监听');
const target = canvas1;
const fakeNative = (type, x, y, extra = {}) => ({
  type, pointerType: 'mouse', button: 0, buttons: type === 'pointerup' ? 0 : 1,
  isTrusted: true, clientX: x, clientY: y, timeStamp: 1000,
  target, preventDefault() {}, stopPropagation() {}, ...extra,
});
for (const fn of docListeners.get('pointerdown') || []) fn(fakeNative('pointerdown', 520, 320));
for (const fn of docListeners.get('pointermove') || []) fn(fakeNative('pointermove', 530, 320));
check(canvas1.style.transform.includes('translate3d'), '双指模式下真实鼠标拖动驱动卡片预览 transform');
check(byId.get('toast').textContent.includes('卡片拖动') || byId.get('toast').textContent.includes('双指缩放'), '实时仲裁器产生胜者 toast');

// 滚轮改变间距（不应抛错）
const vp = byId.get('canvasViewport');
for (const fn of vp.listeners.get('wheel') || []) fn({ deltaY: 240, preventDefault() {} });
// 步长系数 0.6：120 + 240*0.6 = 264
check(byId.get('simSpreadValue').textContent === '264px', '滚轮调整双指间距读数');

// 窗口失焦 -> 桥接调用 arbiter.abort
for (const fn of winListeners.get('blur') || []) fn();
check(true, 'window blur 中止路径执行无异常');

// 配置保存按钮接线（fetch 桩记录不到 PUT 也不应抛错；仅验证点击不炸）
click('cfgSave');
await sleep(50);
check(true, '配置保存按钮点击路径执行');

if (failures > 0) {
  console.error(`\nSMOKE_FAILED: ${failures} 个断言失败`);
  process.exit(1);
}
console.log('\nSMOKE_OK: app.js 接线与重放/模拟器路径全部通过');
process.exit(0);
