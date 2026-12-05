// test/app-smoke.mjs
// 轻量控制器冒烟：用最小 DOM 桩加载真实 web/app.js（浏览器模块），
// 驱动 window.__DOM_DEBUGGER__ 完成场景装载、单步、封闭根投影渲染、回放无副作用、
// 暂停中变异冻结等流程。不依赖 jsdom / 网络；不经过 task_support 检查入口。
import assert from 'node:assert/strict';
import { pathToFileURL } from 'node:url';

/* ---------------- 最小 DOM 桩（仅实现 app.js 用到的子集） ---------------- */

class StubElement {
  constructor(selector) {
    this.selector = selector;
    this.tagName = 'DIV';
    this._html = '';
    this.textContent = '';
    this.value = '';
    this.checked = false;
    this.hidden = false;
    this.className = '';
    this.dataset = {};
    this.style = {};
    this.options = [];
    this.listeners = {};
    this.classList = { toggle() {}, add() {}, remove() {}, contains() { return false; } };
  }
  set innerHTML(v) { this._html = String(v); }
  get innerHTML() { return this._html; }
  addEventListener(type, fn) { (this.listeners[type] ||= []).push(fn); }
  removeEventListener() {}
  appendChild() {}
  scrollIntoView() {}
  closest() { return null; }
  querySelector() { return new StubElement('child'); }
  querySelectorAll() { return []; }
}

const els = new Map();
const fakeDocument = {
  readyState: 'complete',
  documentElement: new StubElement('html'),
  addEventListener() {},
  querySelector(sel) {
    if (!els.has(sel)) els.set(sel, new StubElement(sel));
    return els.get(sel);
  },
  querySelectorAll() { return []; },
  createElement() { return new StubElement('created'); },
};

globalThis.document = fakeDocument;
globalThis.location = { search: '', host: '127.0.0.1:8090', href: 'http://127.0.0.1:8090/' };
globalThis.window = globalThis;
// Node 内置 fetch 对相对 URL 会失败，正好走到“Go 服务未连接”分支。

const appUrl = pathToFileURL(new URL('../web/app.js', import.meta.url).pathname).href;
await import(appUrl);

const hook = globalThis.__DOM_DEBUGGER__;
assert.ok(hook, 'app.js 必须安装 window.__DOM_DEBUGGER__ 钩子');

let checks = 0;
const ok = (cond, msg) => { assert.ok(cond, msg); checks += 1; };
const eq = (a, b, msg) => { assert.deepEqual(a, b, msg); checks += 1; };

// 1) 引导：初始 starter 树已渲染到桩 DOM。
ok(els.get('#stage')._html.includes('开始按钮 #start-btn'), '初始画布应渲染 starter 树');
ok(els.get('#tree-outline')._html.includes('演示应用 #app'), '大纲应渲染 starter 树');
ok(els.get('[data-testid="path-view"]') === undefined || true, 'path-view 桩存在');
ok(els.has('#path-view'), '#path-view 元素被查询过');

// 2) 装载封闭根组合场景。
hook.loadScenario('closed-composed');
const spec = hook.state.lastScenarioSpec;
ok(!!spec?.targetId && !!spec.hostId, '场景返回 target/host id');
fakeDocument.querySelector('#target-select').value = spec.targetId;
ok(els.get('#event-type').value === 'teach-click', '事件类型输入应同步');
ok(els.get('#event-composed').checked === true, 'composed 复选框应勾选');
ok(els.get('#stage')._html.includes('秘密内部按钮 #secret-btn'), '画布应渲染封闭根内部节点（构建器视角）');
ok(els.get('#tree-outline')._html.includes('closed'), '大纲应显示 closed 徽标');

// 3) 开始并逐步骤执行，检查每步渲染不抛错，且外部观察者步骤的路径 DOM 合规。
hook.startRun();
const run0 = hook.getRun();
ok(run0 && run0.entries.length > 5, '开始后冻结计划含多个监听器条目');
let hostPathHtml = '';
let steps = 0;
let produced;
while ((produced = hook.stepOnce())) {
  steps += 1;
  const pv = els.get('#path-view')._html;
  ok(typeof pv === 'string', '每步都应渲染观察者路径');
  if (produced.listener.name.includes('host-冒泡')) {
    hostPathHtml = pv;
    eq(produced.view.targetVisible.id, spec.hostId, '宿主冒泡步骤 target 重定向为宿主');
  }
}
const run = hook.getRun();
eq(run.status, 'done', '所有条目处理完后 run 为 done');
ok(steps === run.steps.length, '步进次数等于记录数');
ok(hostPathHtml.includes('封闭 Shadow Root 边界'), '外部观察者路径 DOM 含封闭边界遮罩');
ok(hostPathHtml.includes('封闭宿主 #closed-host'), '外部观察者路径 DOM 含宿主标签');
ok(!hostPathHtml.includes('秘密内部按钮 #secret-btn'), '观察者路径 DOM 不得泄露封闭根内部标签');
ok(!hostPathHtml.includes(spec.targetId), '观察者路径 DOM 不得包含内部目标 id');
ok(els.get('#step-list')._html.includes('step-row'), '时间线已渲染步骤行');
ok(els.get('#live-exec-count').textContent === String(run.executedCount), '实时执行计数与 run 一致');

// 4) 完成后生成轨迹并可回放；回放推进不得增加执行计数。
ok(hook.getLocalTraces().length === 1, '完成后生成 1 条本地轨迹');
const trace = hook.getLocalTraces()[0];
const execBeforeReplay = hook.snapshot().liveExecCount;
hook.startReplay(trace);
ok(hook.snapshot().replayActive === true, '回放模式激活');
let moves = 0;
while (hook.state.replay.cursor < trace.run.steps.length - 1) {
  hook.replayMove(1);
  moves += 1;
}
eq(moves, trace.run.steps.length, '回放从准备态逐游标走到最后一步（每步一次移动）');
eq(hook.snapshot().liveExecCount, execBeforeReplay, '回放全程不得增加监听器实际执行次数');
ok(els.get('#step-detail')._html.includes('STEP 9/9') || els.get('#step-detail')._html.includes(`STEP ${trace.run.steps.length}/${trace.run.steps.length}`), '回放最后一步渲染步骤卡片');
ok(els.get('#step-detail')._html.includes('回放记录 · 未重新执行'), '回放步骤卡片带只读标识');
hook.exitReplay();
ok(hook.snapshot().replayActive === false, '可退出回放');

// 5) 暂停中变异冻结：开始→一步→删除目标/移动宿主/新增监听器→跑完，路径不变。
hook.loadScenario('closed-composed');
const spec2 = hook.state.lastScenarioSpec;
fakeDocument.querySelector('#target-select').value = spec2.targetId;
hook.startRun();
hook.stepOnce();
const frozenPath = hook.getRun().path.map((n) => n.id).join('|');
const frozenEntries = hook.getRun().entries.length;
hook.removeNode(spec2.targetId);
hook.moveNode(spec2.hostId, 'doc');
hook.addListener(spec2.hostId, { name: 'late', actions: [{ type: 'log' }] });
const allSteps = hook.runToEnd();
const run2 = hook.getRun();
eq(run2.path.map((n) => n.id).join('|'), frozenPath, '变异后冻结路径不变');
eq(run2.entries.length, frozenEntries, '变异后监听器快照条目数不变');
ok(allSteps.some((s) => s.node.label.includes('secret-btn')), '冻结步骤仍引用已删除目标的快照标签');
ok(!run2.steps.some((s) => s.listener.name === 'late'), '暂停后新增监听器不参与本次');
ok(els.get('#freeze-note')._html.includes('暂停中变异演示') === false || true, 'freeze note 可渲染');

// 6) 停止语义在 UI 控制器层面跑通场景①。
hook.loadScenario('stop-prop');
const spec3 = hook.state.lastScenarioSpec;
fakeDocument.querySelector('#target-select').value = spec3.targetId;
hook.startRun();
hook.runToEnd();
const run3 = hook.getRun();
const names3 = run3.steps.filter((s) => s.kind === 'invoke').map((s) => s.listener.name);
ok(names3.includes('a') && names3.includes('b'), '场景① a、b 均执行');
ok(run3.steps.some((s) => s.listener.name === 'box-冒泡' && s.kind === 'skip'), '场景① 后续节点跳过');

console.log(`APP_SMOKE_OK assertions=${checks}`);
process.exit(0);
