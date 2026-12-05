// scripts/dom-smoke.mjs — 可选的真实 DOM 集成冒烟（需要 jsdom：npm i --no-save jsdom）。
// 沙箱禁止绑定本地端口、也无法启动系统浏览器，因此用 jsdom 加载真实 web/index.html
// 与真实 app.js/replay.mjs，并用确定性的“按文本行数估算的块高”替换 jsdom 的零布局，
// 驱动完整应用管线与内置 tour 脚本，捕获运行时错误并断言关键行为。
// 运行：node scripts/dom-smoke.mjs
import { JSDOM } from 'jsdom';
import { readFile } from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const readJson = (rel) => readFile(path.join(root, rel), 'utf8').then(JSON.parse);
const html = await readFile(path.join(root, 'web/index.html'), 'utf8');
const original = await readJson('data/original.json');
const rewrite = await readJson('data/rewrite.json');
const mappingV1 = await readJson('data/mapping.json');
const mappingV2 = await readJson('data/mapping-alt.json');

let failures = 0;
const assert = (cond, msg) => {
  if (cond) console.log('SMOKE OK:', msg);
  else { failures += 1; console.error('SMOKE FAIL:', msg); }
};

// ---------- jsdom 环境 ----------
const dom = new JSDOM(html, { url: 'http://127.0.0.1:8080/', pretendToBeVisual: true });
const W = dom.window;
globalThis.window = W;
globalThis.document = W.document;
globalThis.requestAnimationFrame = (cb) => setTimeout(() => cb(Date.now()), 0);
globalThis.cancelAnimationFrame = (id) => clearTimeout(id);
globalThis.ResizeObserver = class { observe() {} unobserve() {} disconnect() {} };
globalThis.CSS = { escape: (s) => String(s).replace(/[^a-zA-Z0-9_-]/g, '\\$&') };
globalThis.fetch = async (url) => {
  const u = String(url);
  let body;
  if (u.includes('/api/documents/original')) body = original;
  else if (u.includes('/api/documents/rewrite')) body = rewrite;
  else if (u.includes('version=alt')) body = { ok: true, versionId: 'alt', mapping: mappingV2 };
  else if (u.includes('/api/mapping')) body = { ok: true, versionId: 'v1', mapping: mappingV1 };
  else body = { ok: true };
  return { ok: true, status: 200, json: async () => body, text: async () => JSON.stringify(body) };
};

// ---------- 确定性块高模型（模拟真实排版高度，单位 px） ----------
const CPL = 40;
const HEIGHTS = new Map();
for (const d of [original, rewrite]) {
  for (const b of d.blocks) {
    let h;
    if (b.type === 'h2') h = 54;
    else if (b.type === 'list') {
      const lines = (b.items || []).reduce((s, it) => s + Math.max(1, Math.ceil(it.length / 42)), 0);
      h = 60 + lines * 25;
    } else {
      const lines = Math.max(1, Math.ceil((b.text || '').length / CPL));
      h = 58 + lines * 26 + 10;
      if (b.type === 'note') h += 14;
    }
    HEIGHTS.set(b.id, h);
  }
}
const SCROLLER_H = 760;
const GAP = 12;

function itemHeight(el) {
  if (el.classList?.contains('fold-marker')) return 34;
  const id = el.dataset?.blockId;
  return HEIGHTS.get(id) ?? 96;
}
function contentYOf(el) {
  const content = el.parentElement;
  let y = 2; // .pane-content padding-top
  for (const sib of content.children) {
    if (sib === el) break;
    y += itemHeight(sib) + GAP;
  }
  return y;
}
const origRect = W.Element.prototype.getBoundingClientRect;
W.Element.prototype.getBoundingClientRect = function patchedRect() {
  if (this.id === 'scroll-left' || this.id === 'scroll-right') {
    return { top: 0, left: 0, right: 900, bottom: SCROLLER_H, width: 900, height: SCROLLER_H, x: 0, y: 0 };
  }
  if (this.classList?.contains('block') || this.classList?.contains('fold-marker')) {
    const sc = this.closest('.pane-scroll');
    const scrollTop = sc?.scrollTop || 0;
    const top = contentYOf(this) - scrollTop;
    const h = itemHeight(this);
    return { top, left: 0, right: 820, bottom: top + h, width: 820, height: h, x: 0, y: top };
  }
  return origRect.call(this);
};
const origOffsetH = Object.getOwnPropertyDescriptor(W.HTMLElement.prototype, 'offsetHeight');
Object.defineProperty(W.HTMLElement.prototype, 'offsetHeight', {
  configurable: true,
  get() {
    if (this.id === 'scroll-left' || this.id === 'scroll-right') return SCROLLER_H;
    if (this.classList?.contains('block') || this.classList?.contains('fold-marker')) return itemHeight(this);
    return origOffsetH?.get ? origOffsetH.get.call(this) : 0;
  },
});
Object.defineProperty(W.Element.prototype, 'clientHeight', {
  configurable: true,
  get() {
    if (this.id === 'scroll-left' || this.id === 'scroll-right') return SCROLLER_H;
    return 0;
  },
});
Object.defineProperty(W.Element.prototype, 'scrollHeight', {
  configurable: true,
  get() {
    if (this.id === 'scroll-left' || this.id === 'scroll-right') {
      const content = this.querySelector('.pane-content');
      if (!content) return SCROLLER_H;
      let total = 2 + 48;
      for (const sib of content.children) total += itemHeight(sib) + GAP;
      return total;
    }
    return 0;
  },
});
for (const id of ['scroll-left', 'scroll-right']) {
  const el = W.document.getElementById(id);
  Object.defineProperty(el, 'scrollTop', { value: 0, writable: true, configurable: true });
}

// ---------- 加载真实 app.js ----------
const appUrl = pathToFileURL(path.join(root, 'web/app.js')).href;
await import(appUrl);
const app = W.__compareApp;
assert(!!app, 'app.js 加载并暴露 window.__compareApp');

// 等待 boot 完成（fetch 桩即时返回）。
for (let i = 0; i < 100 && (!app.mapping || !app.scrollers.left); i += 1) {
  await new Promise((r) => setTimeout(r, 20));
}
assert(app.mapping?.version === 'manual-v1', `初始对应表为 manual-v1（实际 ${app.mapping?.version}）`);
assert(W.document.querySelectorAll('#content-left .block').length === original.blocks.length,
  `左栏渲染 ${original.blocks.length} 个块`);
assert(W.document.querySelectorAll('#content-right .block').length === rewrite.blocks.length,
  `右栏渲染 ${rewrite.blocks.length} 个块`);
assert(W.document.querySelectorAll('.chip-none').length >= 8, '未对应块显示“无对照”徽标');
// G2 在左栏 1 个块、右栏 3 个块，每个成员块都带 G2 徽标按钮，共 4 个。
assert(W.document.querySelectorAll('[data-locate-gid="G2"]').length === 4, 'G2 组徽标在 1+3 个成员块上均出现');

const flushEvents = [];
app.arb.onEvent((ev) => { if (ev.type === 'flush') flushEvents.push(ev); });
const waitFrame = (ms = 60) => new Promise((r) => setTimeout(r, ms));

// ---------- 真实 DOM 点击折叠委托 ----------
const foldBtn = W.document.querySelector('[data-fold-id="o-3-4"]');
assert(!!foldBtn, '找到 o-3-4 的折叠按钮');
foldBtn.click();
await waitFrame(30);
assert(app.collapsed.has('o-3-4'), '点击折叠按钮后稳定 ID 进入折叠集');
assert(!W.document.querySelector('#content-left .block[data-block-id="o-3-4"]'), '折叠后原块元素被占位条替代（高度 0）');
assert(!!W.document.querySelector('.fold-marker[data-fold-open="o-3-4"]'), '出现折叠占位条');
W.document.querySelector('.fold-marker[data-fold-open="o-3-4"]').click();
await waitFrame(30);
assert(!app.collapsed.has('o-3-4'), '点击占位条展开恢复');

// ---------- 一对多投影（真实 app 管线 + 几何） ----------
app.resetDemo();
await waitFrame(80);
app.replayGotoGroup('left', 'G2', 0.5);
await waitFrame(80);
let d = app.lastDecision;
assert(d?.action === 'project' && d.groupId === 'G2', `G2 中部输入产生 project 决策（${d?.action}/${d?.groupId}）`);
assert(Number.isFinite(d?.targetScrollY) && d.targetScrollY > 0, `目标滚动像素为有限正值 ${Math.round(d?.targetScrollY)}`);
assert(Math.abs(app.scrollers.right.scrollTop - d.targetScrollY) < 1, '仲裁器把投影值写入右栏 scrollTop');
assert(app.arb.driver.pane === 'left' && app.arb.driver.seq >= 1, '左栏重放输入取得主导权');
const g2Log = W.document.querySelector('#trace-list').textContent;
assert(g2Log.includes('G2') && g2Log.includes('r='), '轨迹日志记录 G2 比例投影');

// ---------- 空对应：目标保持 ----------
const rightBefore = app.scrollers.right.scrollTop;
app.replayGotoBlock('left', 'o-admin-1');
await waitFrame(80);
d = app.lastDecision;
assert(d?.action === 'hold' && d.reason === 'unmatched' && d.notice === '无对照',
  `o-admin-1 为未对应块 → hold/无对照（${d?.reason}）`);
assert(app.scrollers.right.scrollTop === rightBefore, '未对应块不移动目标窗格');

// ---------- 零高度目标组 ----------
app.toggleCollapse('r-4-3', { replay: true, collapsed: true });
app.replayGotoGroup('left', 'G8', 0.3);
await waitFrame(80);
d = app.lastDecision;
assert(d?.action === 'hold' && d.reason === 'target-empty', `G8 目标唯一块折叠 → target-empty（${d?.reason}）`);
assert(W.document.querySelector('#stat-notice').textContent.includes('无可见对照'), '状态条显示“无可见对照”');
app.toggleCollapse('r-4-3', { replay: true, collapsed: false });
await waitFrame(60);

// ---------- 双侧突发：序号后者为准 ----------
app.resetDemo();
await waitFrame(80);
const seq0 = app.arb.seq;
app.replayWheel('left', 200);
app.replayWheel('right', 200);
app.replayWheel('left', 120);
app.replayWheel('right', 120);
assert(app.arb.seq === seq0 + 4, '突发 4 个输入分配连续序号');
assert(app.arb.driver.pane === 'right' && app.arb.driver.seq === seq0 + 4, '最后接收的右栏输入为主导');
await waitFrame(100);
d = app.lastDecision;
assert(d?.sourceY !== undefined, '合并帧按最新主导（右栏）执行投影/决策');

// ---------- 联动关闭/恢复 ----------
app.setLink(false);
const decisionBeforeOff = app.lastDecision;
app.replayWheel('right', 300);
await waitFrame(120);
assert(app.arb.linkEnabled === false, '联动可关闭');
assert(app.lastDecision === decisionBeforeOff, '联动关闭期间帧刷新不执行投影（lastDecision 不更新）');
app.selectPane('left', true);
app.setLink(true);
await waitFrame(150);
assert(app.arb.linkEnabled === true && app.arb.driver.pane === 'left', '恢复联动以选定的左栏为主导');
assert(app.lastDecision !== decisionBeforeOff && ['project', 'hold'].includes(app.lastDecision?.action),
  '恢复后立即以选定左栏重新执行投影决策');

// ---------- 对应表更新 ----------
await app.loadMappingVersion('alt');
assert(app.mapping.version === 'manual-v2', 'Go 数据桩下载入 manual-v2');
assert(W.document.querySelectorAll('[data-locate-gid="G14"]').length >= 1, 'v2 新增 G14 徽标渲染');
assert(W.document.querySelector('#mapping-version').value === 'alt', '版本选择器同步为 alt');
await app.loadMappingVersion('v1');
assert(app.mapping.version === 'manual-v1', '切回 manual-v1');

// ---------- 完整 tour 回放脚本（4× 速度，覆盖全部事件类型） ----------
W.document.getElementById('speed-select').value = '4';
const tourPromise = app.runScenario('tour');
const timeout = new Promise((_, rej) => setTimeout(() => rej(new Error('tour 脚本超时')), 120000));
await Promise.race([tourPromise, timeout]);
await waitFrame(100);
const stateText = W.document.getElementById('replay-state').textContent;
assert(stateText.includes('完成'), `tour 脚本播放完成（状态：${stateText}）`);
const traceRows = W.document.querySelectorAll('#trace-list li').length;
assert(traceRows > 20, `轨迹面板生成 ${traceRows} 行输入/投影/仲裁记录`);
const traceText = W.document.querySelector('#trace-list').textContent;
assert(traceText.includes('回声抑制') || flushEvents.length > 0, '轨迹包含仲裁记录或投影事件');
assert(!traceText.includes('undefined') && !traceText.includes('NaN'), '轨迹中没有 undefined / NaN');

// ---------- 录制器接口 ----------
const recBtn = W.document.getElementById('btn-record');
recBtn.click();
assert(app.replayController.recording === true, '录制状态开启');
app.replayWheel('left', 123);
app.setSplit(40);
recBtn.click();
assert(app.replayController.recording === false, '再次点击停止录制');
assert(W.document.getElementById('btn-replay-record').disabled === false, '录制结果可回放按钮已启用');

dom.window.close();
if (failures) {
  console.error(`\nDOM_SMOKE_FAILED ${failures} 项`);
  process.exit(1);
}
console.log('\nDOM_SMOKE_ALL_OK');
// 显式退出：jsdom 拆毁后仍可能有防抖/Toast/回声看门狗定时器，避免其在 teardown 中报错。
process.exit(0);
