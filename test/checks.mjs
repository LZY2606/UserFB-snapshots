// test/checks.mjs — 任务要求的检查入口（由 task_support/run-checks.mjs --worker 加载）。
// 导出 checks：normal / counterexample / recovery 三组，名称与 materials/cases.json
// 的三个用例一一对应。每组都调用真实实现：
//   - web/js/viewport-core.mjs 的 planReveal / planCaseInput / createOrchestrator /
//     createScriptedEnv（浏览器面板与本检查共用的同一份核心）；
//   - web/js/sim-scenarios.mjs 中面板实际使用的重放脚本；
//   - Go 服务端实现通过 `go test ./...`（httptest，不占用端口）验证。

import { existsSync, readFileSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { spawnSync } from 'node:child_process';

import {
  planCaseInput,
  planReveal,
  createOrchestrator,
  createScriptedEnv,
} from '../web/js/viewport-core.mjs';
import { SCENARIOS, MERGE_PAIR } from '../web/js/sim-scenarios.mjs';

const here = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(here, '..');

const casesData = JSON.parse(
  readFileSync(path.join(repoRoot, 'materials', 'cases.json'), 'utf8'),
);
const caseByName = Object.fromEntries(casesData.cases.map((c) => [c.name, c]));

const REPO_FILES = [
  'go.mod',
  'main.go',
  'main_test.go',
  'web/index.html',
  'web/css/app.css',
  'web/js/viewport-core.mjs',
  'web/js/sim-scenarios.mjs',
  'web/js/app.mjs',
  'web/js/selftest.mjs',
  'docs/BROWSER-DEMO.md',
  'README.md',
];

/** 用手动帧队列驱动编排器，返回 { frames, orch, env }。 */
function makeManualOrchestrator(initialSnapshot) {
  const env = createScriptedEnv(initialSnapshot);
  const frames = [];
  const orch = createOrchestrator({
    env,
    scheduleFlush: (fn) => frames.push(fn),
    now: () => 1000,
  });
  return { env, frames, orch };
}

function drain(frames) {
  while (frames.length > 0) frames.shift()();
}

/* ------------------------------------------------------------------ */
/* normal：480/450/内层余量20 -> 内层20 + 外层10，最终可见             */
/* ------------------------------------------------------------------ */
const normal = {
  name: 'normal',
  async run(c) {
    const input = caseByName.normal.input;
    c.equal(input.caret_bottom, 480, 'normal 用例输入 caret_bottom=480');
    c.equal(input.visible_bottom, 450, 'normal 用例输入 visible_bottom=450');
    c.equal(input.inner_remaining, 20, 'normal 用例输入 inner_remaining=20');

    // 1) 直接消费 cases.json 扁平输入的纯规划结果
    const plan = planCaseInput(input);
    c.equal(plan.needed, 30, '需位移 = 480 - 450 = 30');
    c.equal(plan.innerDelta, 20, '先消费最内层余量 20');
    c.equal(plan.outerDelta, 10, '剩余 10 传给外层');
    c.equal(plan.caretAfter.bottom, input.visible_bottom, '最终光标底边恰好等于可见底 450');
    c.ok(plan.revealed && plan.unmet === 0, '最终光标完全可见、无未满足余量');

    // 2) 走真实编排器 + 脚本环境（与浏览器面板同一代码路径）
    const world = makeManualOrchestrator({
      source: 'test:normal',
      safeRect: { top: Number.NEGATIVE_INFINITY, bottom: input.visible_bottom, left: Number.NEGATIVE_INFINITY, right: Number.POSITIVE_INFINITY },
      target: { kind: 'caret', id: 'bottom-field', rect: { top: input.caret_bottom - 24, bottom: input.caret_bottom, left: 16, right: 360 } },
      chain: [
        { id: 'formScroll', scrollTop: 0, minScrollTop: 0, maxScrollTop: input.inner_remaining },
        { id: 'pageScroll', scrollTop: 0, minScrollTop: 0, maxScrollTop: 100000 },
      ],
    });
    world.orch.request('focus:f-note');
    c.equal(world.frames.length, 1, '一次请求调度一帧');
    drain(world.frames);
    const trace = world.orch.lastTrace;
    c.equal(world.orch.flushCount, 1, 'normal 只执行一次调整');
    const innerWrite = trace.writes.find((w) => w.id === 'formScroll');
    const outerWrite = trace.writes.find((w) => w.id === 'pageScroll');
    c.ok(innerWrite && innerWrite.delta === 20 && innerWrite.toScrollTop === 20, '编排器写内层绝对位置 0->20');
    c.ok(outerWrite && outerWrite.delta === 10 && outerWrite.toScrollTop === 10, '编排器写外层绝对位置 0->10');
    c.equal(trace.caretAfter.bottom, 450, '刷新后投影光标底边=450（可核对坐标）');
    c.equal(trace.outcome, 'adjusted', '轨迹 outcome=adjusted');

    // 3) 面板实际随包发布的 keyboard-open 场景必须复现同一组数值
    const panelWorld = makeManualOrchestrator(SCENARIOS['keyboard-open']);
    panelWorld.orch.request(SCENARIOS['keyboard-open'].reason);
    drain(panelWorld.frames);
    const panelTrace = panelWorld.orch.lastTrace;
    c.equal(panelTrace.writes.find((w) => w.id === 'formScroll').delta, 20, '面板键盘场景：内层 +20');
    c.equal(panelTrace.writes.find((w) => w.id === 'pageScroll').delta, 10, '面板键盘场景：外层 +10');
    c.equal(panelTrace.caretAfter.bottom, 450, '面板键盘场景：光标落在 safe.bottom=450');
    c.equal(panelTrace.source, 'sim:replay', '面板场景明确标记为模拟观测');

    // 4) 交付物与 Go 服务端真实实现（httptest，不绑定端口）
    for (const file of REPO_FILES) {
      c.ok(existsSync(path.join(repoRoot, file)), `交付文件存在：${file}`);
    }
    const indexHtml = readFileSync(path.join(repoRoot, 'web', 'index.html'), 'utf8');
    c.ok(indexHtml.includes('visualViewport'), '页面包含 visualViewport 真实观测入口');
    c.ok(indexHtml.includes('id="vpPanel"'), '页面包含显式视口模型面板');
    c.ok(indexHtml.includes('id="formScroll"') && indexHtml.includes('id="actionBar"'), '页面包含内层滚动表单与底部操作条');

    const goTest = spawnSync('go', ['test', './...'], {
      cwd: repoRoot,
      encoding: 'utf8',
      timeout: 120000,
      env: {
        ...process.env,
        GOCACHE: path.join(repoRoot, '.cache', 'go-build'),
        GOPATH: path.join(repoRoot, '.cache', 'gopath'),
        GOTOOLCHAIN: 'local',
      },
    });
    c.equal(goTest.status, 0, `go test ./... 通过（${(goTest.stdout || '') + (goTest.stderr || '').slice(-400)}）`);
  },
};

/* ------------------------------------------------------------------ */
/* counterexample：连续事件合并，只按最新视口与 b 的几何算一次           */
/* ------------------------------------------------------------------ */
const counterexample = {
  name: 'counterexample',
  async run(c) {
    const ce = caseByName.counterexample.input;
    c.equal(JSON.stringify(ce.queued_events), JSON.stringify(['keyboard-resize', 'toolbar-resize']), '用例排队事件为 keyboard-resize + toolbar-resize');
    c.equal(ce.latest_caret, 'b', '最新焦点为 b');

    // 同一安全矩形（键盘弹出后的可见底 450）；a 越界 40，b 仅越界 12。
    const safeRect = { top: 56, bottom: 450, left: 0, right: 390 };
    const caretA = { top: 470, bottom: 490, left: 16, right: 200 };
    const caretB = { top: 452, bottom: 462, left: 16, right: 360 };
    const chainAtStart = () => ([
      { id: 'formScroll', scrollTop: 540, minScrollTop: 0, maxScrollTop: 560 }, // 内层余量 20
      { id: 'pageScroll', scrollTop: 120, minScrollTop: 0, maxScrollTop: 1200 },
    ]);

    // 参考计划：若错误地沿用 a，会得到 inner+20 / outer+20；b 的正确计划是 inner+12 / outer+0。
    const planA = planReveal({ caretRect: caretA, safeRect, chain: chainAtStart() });
    const planB = planReveal({ caretRect: caretB, safeRect, chain: chainAtStart() });
    c.equal(planA.innerDelta, 20, '参考：a 的内层补偿为 20');
    c.equal(planA.outerDelta, 20, '参考：a 的外层补偿为 20（旧补偿）');
    c.equal(planB.innerDelta, 12, '参考：b 的内层补偿为 12');
    c.equal(planB.outerDelta, 0, '参考：b 内层余量足够，外层为 0');

    const world = makeManualOrchestrator({
      source: 'test:counterexample',
      safeRect,
      target: { kind: 'caret', id: 'a', rect: { ...caretA } },
      chain: chainAtStart(),
    });

    // 事件 1：keyboard-resize 到达时，世界还是旧焦点 a 的几何
    world.orch.request(ce.queued_events[0]);
    // 事件 2：toolbar-resize 同帧到达，布局更新且焦点已切到 b（最新布局）
    world.env.load({
      safeRect,
      target: { kind: 'caret', id: 'b', rect: { ...caretB } },
      caretRect: { ...caretB },
      chain: chainAtStart(),
    });
    world.orch.request(ce.queued_events[1], { queued: ce.queued_events });

    c.equal(world.frames.length, 1, '两个连续事件只调度一个刷新帧');
    drain(world.frames);

    c.equal(world.orch.flushCount, 1, '合并后只执行一次调整（没有为 a 单独补偿）');
    const trace = world.orch.lastTrace;
    c.equal(trace.targetId, 'b', '唯一一次调整使用最新焦点 b');
    c.equal(trace.plan.needed, planB.needed, '调整需求量来自 b（12）而非 a（40）');
    c.equal(trace.plan.innerDelta, 12, '实际内层增量 = b 的 12，不是 a 的 20');
    c.equal(trace.plan.outerDelta, 0, '实际外层增量 = 0，未沿用 a 的外层 20');
    c.equal(trace.writes.length, 1, '只产生一次容器写入');
    c.equal(trace.writes[0].id, 'formScroll', '写入发生在最内层容器');
    c.equal(trace.writes[0].delta, 12, '写入增量 12');
    c.equal(trace.writes[0].toScrollTop, 552, '绝对目标位置 540 + 12 = 552（非累加）');
    c.equal(world.env.writeLog.length, 1, '环境侧只记录到一次滚动写入');
    c.equal(trace.caretAfter.bottom, 450, 'b 的光标最终落在安全底 450');

    // 再发一轮相同最新布局的 resize：上一次调整后 b 已可见，不得重复补偿
    world.orch.request('late-resize');
    drain(world.frames);
    const second = world.orch.lastTrace;
    c.equal(world.orch.flushCount, 2, '第二轮事件产生第二次刷新');
    c.equal(second.plan.needed, 0, '最新布局下 b 已可见，需求量 0');
    c.equal(second.writes.length, 0, '第二轮零写入（补偿不会重复累加）');
    const innerNow = world.env.measure().chain.find((n) => n.id === 'formScroll');
    c.equal(innerNow.scrollTop, 552, '内层位置稳定在 552');

    // 面板自带的“连续事件合并演示”数据也必须满足同一性质
    const mergeWorld = makeManualOrchestrator(MERGE_PAIR.first);
    mergeWorld.orch.request(MERGE_PAIR.first.reason);
    mergeWorld.env.load(MERGE_PAIR.latest);
    mergeWorld.orch.request(MERGE_PAIR.latest.reason, { queued: ['keyboard-resize', 'toolbar-resize'] });
    drain(mergeWorld.frames);
    c.equal(mergeWorld.orch.flushCount, 1, '面板合并演示：一帧一次调整');
    c.equal(mergeWorld.orch.lastTrace.targetId, MERGE_PAIR.latest.target.id, '面板合并演示采用最新焦点');
    c.equal(mergeWorld.orch.lastTrace.plan.innerDelta, 12, '面板合并演示增量来自 b');
  },
};

/* ------------------------------------------------------------------ */
/* recovery：已可见控件遇到 toolbar-hide，不无故滚动                    */
/* ------------------------------------------------------------------ */
const recovery = {
  name: 'recovery',
  async run(c) {
    const rc = caseByName.recovery.input;
    c.equal(rc.caret_visible, true, 'recovery 输入：caret_visible=true');
    c.equal(rc.resize_only, 'toolbar-hide', 'recovery 输入：resize_only=toolbar-hide');
    c.ok(caseByName.recovery.expected.includes('不无故滚动'), '用例期望声明“不无故滚动已可见控件”');

    // 面板 toolbar-collapse 脚本正是该场景：工具栏 56->0，光标 T120/B140，
    // 安全矩形 T0/B780，光标完全在内部。
    const scenario = SCENARIOS['toolbar-collapse'];
    c.equal(scenario.model.toolbarH, 0, '重放脚本中工具栏已收缩为 0');
    c.ok(scenario.caretRect.bottom <= scenario.safeRect.bottom && scenario.caretRect.top >= scenario.safeRect.top,
      '脚本初始光标即位于安全矩形内');

    const world = makeManualOrchestrator(scenario);
    const before = world.env.measure();
    const beforeInner = before.chain.find((n) => n.id === 'formScroll').scrollTop;
    const beforeOuter = before.chain.find((n) => n.id === 'pageScroll').scrollTop;

    world.orch.request(`resize:${rc.resize_only}`);
    drain(world.frames);

    const trace = world.orch.lastTrace;
    c.equal(trace.plan.needed, 0, '已可见时所需位移为 0');
    c.equal(trace.plan.innerDelta, 0, '内层增量 0');
    c.equal(trace.plan.outerDelta, 0, '外层增量 0');
    c.equal(trace.writes.length, 0, '没有任何滚动写入');
    c.equal(trace.adjusted, false, '轨迹标记 adjusted=false');
    c.equal(trace.outcome, 'already-visible', 'outcome=already-visible');

    const after = world.env.measure();
    c.equal(after.chain.find((n) => n.id === 'formScroll').scrollTop, beforeInner, '内层 scrollTop 保持不变');
    c.equal(after.chain.find((n) => n.id === 'pageScroll').scrollTop, beforeOuter, '外层 scrollTop 保持不变');
    c.equal(world.env.writeLog.length, 0, '环境未收到写滚动调用');
    c.equal(trace.caretAfter.bottom, scenario.caretRect.bottom, '光标坐标未被改变');
  },
};

export const checks = [normal, counterexample, recovery];
