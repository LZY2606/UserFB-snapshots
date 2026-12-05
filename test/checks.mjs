// test/checks.mjs
// 任务契约检查：导出 checks 数组，包含 normal / counterexample / recovery 三组。
// 运行入口：node task_support/run-checks.mjs（也可直接 node test/checks.mjs 自行执行）。
// 所有断言都调用 web/engine.js 中真实的教学分发器实现；另对页面接线做静态断言。

import fs from 'node:fs';
import assert from 'node:assert/strict';
import { fileURLToPath, pathToFileURL } from 'node:url';
import {
  createModel,
  ensureDocument,
  addElement,
  attachShadow,
  addListener,
  createRun,
  advance,
  runToEnd,
  getRecordedStep,
  modelToJSON,
  removeNode,
  moveNode,
} from '../web/engine.js';

const here = (p) => fileURLToPath(new URL(p, import.meta.url));

// 构造 cases.json 中 normal/counterexample 共用的最小场景：
// document > page > target(#case-target)，target 上有监听器 a、b，page 上有祖先监听器。
function buildStopScenario(stopMode) {
  const model = createModel();
  ensureDocument(model);
  const page = addElement(model, { parentId: 'doc', tag: 'section', label: '页面容器 #page' });
  const target = addElement(model, { parentId: page.id, tag: 'button', label: '案例目标 #case-target' });
  addListener(model, page.id, {
    name: 'ancestor-bubble',
    capture: false,
    actions: [{ type: 'log', text: '祖先节点监听器执行' }],
  });
  addListener(model, target.id, {
    name: 'a',
    capture: false,
    actions: [
      { type: 'log', text: 'a 被调用' },
      { type: 'stop', mode: stopMode }, // 'propagation' | 'immediate'
    ],
  });
  addListener(model, target.id, {
    name: 'b',
    capture: false,
    actions: [
      { type: 'log', text: 'b 被调用' },
      { type: 'counter', key: 'bCalls' },
    ],
  });
  const run = createRun(model, { type: 'case-click', composed: true, targetId: target.id });
  const steps = runToEnd(run);
  return { model, page, target, run, steps };
}

function executedNames(run) {
  return run.steps.filter((s) => s.kind === 'invoke').map((s) => s.listener.name);
}

function skippedByName(run) {
  const map = new Map();
  for (const s of run.steps) {
    if (s.kind === 'skip') map.set(s.listener.name, s.skipReason);
  }
  return map;
}

// 回放：只按游标读取已记录步骤，绝不调用 advance。
function replayRecorded(trace) {
  const seen = [];
  for (let cursor = -1; cursor < trace.run.steps.length; cursor += 1) {
    const step = getRecordedStep(trace, cursor);
    if (step) seen.push(step.seq);
  }
  return seen;
}

export const checks = [
  {
    name: 'normal',
    async run(c) {
      // cases.json normal：a = stopPropagation -> 当前节点的 b 仍执行，后续节点不执行。
      const { run, target, page } = buildStopScenario('propagation');

      c.equal(executedNames(run), ['a', 'b'], 'stopPropagation 后同节点剩余监听器 b 必须仍按注册顺序执行');
      const skipped = skippedByName(run);
      c.equal(skipped.get('ancestor-bubble'), 'stopPropagation', '后续祖先节点的监听器必须以 stopPropagation 原因跳过');
      c.ok(!skipped.has('b'), 'b 属于当前目标节点，不应被标记跳过');

      const bStep = run.steps.find((s) => s.listener.name === 'b');
      c.equal(bStep.kind, 'invoke', 'b 的步骤必须是实际执行记录');
      c.equal(bStep.phase, 'target', '目标节点上的监听器处于 target 阶段');
      c.equal(run.counters.bCalls, 1, 'b 的计数器副作用应恰好发生一次');
      c.equal(run.propagationStopped, true, 'run 应记录 propagationStopped');
      c.equal(run.immediateStopped, false, 'stopPropagation 不应置位 immediateStopped');
      c.equal(run.executedCount, 2, '实际执行监听器数为 2（a、b）');
      c.equal(run.skippedCount, 1, '仅祖先监听器 1 条被跳过');

      // 路径与监听器快照在开始时冻结：分发结束后删除目标与祖先，run 记录仍完整可用。
      // （这里 run 已跑完；再验证 createRun 之后的变异不影响已冻结计划。）
      const model2 = createModel();
      ensureDocument(model2);
      const p2 = addElement(model2, { parentId: 'doc', label: 'p2' });
      const t2 = addElement(model2, { parentId: p2.id, label: 't2' });
      addListener(model2, t2.id, { name: 'frozen-a', actions: [{ type: 'log' }] });
      const frozenRun = createRun(model2, { type: 'x', composed: true, targetId: t2.id });
      const frozenPathIds = frozenRun.path.map((n) => n.id);
      const frozenEntryCount = frozenRun.entries.length;
      addListener(model2, t2.id, { name: 'late-listener', actions: [{ type: 'log' }] });
      // 暂停期间删除目标节点并移动其父节点
      removeNode(model2, t2.id);
      moveNode(model2, p2.id, 'doc');
      c.equal(frozenRun.path.map((n) => n.id), frozenPathIds, '暂停后删除/移动节点不得改变本次冻结路径');
      c.equal(frozenRun.entries.length, frozenEntryCount, '暂停后新注册监听器不得进入本次监听器集合');
      const steps2 = runToEnd(frozenRun);
      c.equal(steps2.map((s) => s.listener.name), ['frozen-a'], '冻结快照中的旧监听器照常执行，迟到监听器不参与本次事件');
      c.equal(steps2[0].node.label, 't2', '即使目标已从模型删除，步骤仍引用冻结快照标签');

      // 回放已记录步骤不得再次执行副作用：序列化轨迹后做纯读取回放，计数器不变。
      const trace = { id: 'tr-check-normal', run: JSON.parse(JSON.stringify(run)) };
      const countersBefore = { ...run.counters };
      const replaySeqs = replayRecorded(trace);
      c.equal(replaySeqs.length, run.steps.length, '回放应遍历全部已记录步骤');
      c.equal(run.counters.bCalls, countersBefore.bCalls, '回放不得再次触发计数器副作用');
      c.equal(JSON.stringify(replaySeqs), JSON.stringify(run.steps.map((s) => s.seq)), '回放序列与记录顺序一致');

      // 页面必须存在并接线到真实引擎。
      const html = fs.readFileSync(here('../web/index.html'), 'utf8');
      c.ok(html.includes('data-testid="path-view"'), '页面包含观察者路径容器 data-testid=path-view');
      c.ok(html.includes('/app.js'), '页面以原生 ES 模块加载 /app.js');
      const appJs = fs.readFileSync(here('../web/app.js'), 'utf8');
      c.ok(appJs.includes('createRun') && appJs.includes('advance'), 'app.js 必须调用引擎的 createRun/advance');
    },
  },

  {
    name: 'counterexample',
    async run(c) {
      // cases.json counterexample：a = stopImmediatePropagation -> b 不执行。
      const { run } = buildStopScenario('immediate');

      c.equal(executedNames(run), ['a'], 'stopImmediatePropagation 后只有 a 执行，b 必须被立即阻止');
      const skipped = skippedByName(run);
      c.equal(skipped.get('b'), 'stopImmediatePropagation', '同节点剩余监听器 b 必须以 stopImmediatePropagation 跳过');
      c.equal(skipped.get('ancestor-bubble'), 'stopImmediatePropagation', '后续节点监听器同样跳过');
      c.equal(run.immediateStopped, true, 'run 应记录 immediateStopped');
      c.equal(run.propagationStopped, true, '立即停止必然同时停止传播');
      c.equal(run.executedCount, 1, '实际执行监听器数为 1（仅 a）');
      c.equal(run.skippedCount, 2, 'b 与祖先监听器共 2 条被跳过');
      c.equal(run.counters.bCalls, undefined, 'b 的计数器副作用绝不能发生');

      const bStep = run.steps.find((s) => s.listener.name === 'b');
      c.equal(bStep.kind, 'skip', 'b 的记录应为 skip');
      c.equal(bStep.eventStateAfter.immediateStopped, true, 'b 被跳过时事件状态应已为 immediateStopped');

      // 与普通 stopPropagation 对照：语义差异必须可被区分。
      const normal = buildStopScenario('propagation');
      c.ok(normal.run.steps.some((s) => s.listener.name === 'b' && s.kind === 'invoke'), '对照组：stopPropagation 下 b 确实执行');
      c.ok(run.steps.some((s) => s.listener.name === 'b' && s.kind === 'skip'), '实验组：stopImmediate 下 b 确实跳过');
    },
  },

  {
    name: 'recovery',
    async run(c) {
      // cases.json recovery：closed root + composed=true + 外部观察者 -> 显示宿主 target，不泄露内部路径。
      const model = createModel();
      ensureDocument(model);
      const page = addElement(model, { parentId: 'doc', tag: 'section', label: '页面 #page' });
      const host = addElement(model, { parentId: page.id, tag: 'div', label: '封闭宿主 #closed-host' });
      const secretLabel = '秘密内部按钮 secret-inner-9f3c';
      const root = attachShadow(model, host.id, 'closed', 'closed-root-9f3c');
      const wrap = addElement(model, { parentId: root.id, tag: 'div', label: '影子容器 #shadow-wrap' });
      const secret = addElement(model, { parentId: wrap.id, tag: 'button', label: secretLabel });

      addListener(model, page.id, { name: 'page-capture', capture: true, actions: [{ type: 'log', text: '页面捕获' }] });
      addListener(model, page.id, { name: 'page-bubble', capture: false, actions: [{ type: 'log', text: '页面冒泡' }] });
      addListener(model, host.id, {
        name: 'host-outside-observer',
        capture: false,
        actions: [{ type: 'counter', key: 'hostCalls' }, { type: 'log', text: '{target} 上的外部监听器' }],
      });
      addListener(model, root.id, { name: 'closed-root-bubble', capture: false, actions: [{ type: 'log', text: '封闭根自身收到冒泡' }] });
      addListener(model, wrap.id, { name: 'wrap-bubble', capture: false, actions: [{ type: 'log', text: '影子容器冒泡' }] });
      addListener(model, secret.id, { name: 'secret-target-listener', capture: false, actions: [{ type: 'log', text: '内部目标监听器' }] });

      const run = createRun(model, { type: 'recovery-click', composed: true, targetId: secret.id });
      const outcome = runToEnd(run);

      c.ok(outcome.length > 0, '分发应产生步骤记录');
      c.equal(executedNames(run).includes('host-outside-observer'), true, 'composed=true 时事件应穿越封闭边界，宿主外部监听器执行');
      c.equal(run.counters.hostCalls, 1, '宿主外部监听器副作用执行一次');

      const hostStep = run.steps.find((s) => s.listener.name === 'host-outside-observer');
      c.ok(!!hostStep, '必须存在宿主外部观察者的步骤');
      const view = hostStep.view;
      c.equal(view.targetVisible.id, host.id, '外部观察者看到的 target 必须重定向为宿主');
      c.equal(view.targetVisible.retargeted, true, '该 target 必须标记为 retargeted');
      const viewJson = JSON.stringify(view);
      c.ok(!viewJson.includes(secretLabel), '外部观察者路径数据不得包含封闭根内部节点标签');
      c.ok(!viewJson.includes(secret.id), '外部观察者路径数据不得包含封闭根内部节点 id');
      c.ok(!viewJson.includes(wrap.id), '外部观察者路径数据不得包含内部容器 id');
      c.ok(view.items.some((i) => i.kind === 'boundary-hidden' && i.mode === 'closed'), '路径中必须出现 closed 边界遮罩项');
      const hiddenChip = view.items.find((i) => i.kind === 'boundary-hidden');
      c.equal(hiddenChip.hiddenCount, 2, '封闭遮罩应报告被隐藏的内部节点数（wrap + secret，不含 shadow root 自身）');
      c.equal(hiddenChip.hostId, host.id, '遮罩项应指向宿主');
      c.ok(!('hiddenNodes' in hiddenChip), 'closed 遮罩不得携带 hiddenNodes 内部引用');
      c.ok(view.items.some((i) => i.kind === 'node' && i.id === host.id && i.role === 'visible-target'), '宿主节点在外部路径中标记为可见 target');
      c.ok(view.items.filter((i) => i.kind === 'node').every((i) => i.id !== secret.id && i.id !== wrap.id), '外部路径的节点项中不得出现封闭根内部节点');

      // 内部观察者（目标监听器）必须能看到本根内部完整路径与真实目标。
      const innerStep = run.steps.find((s) => s.listener.name === 'secret-target-listener');
      c.ok(!!innerStep, '内部目标监听器步骤存在');
      c.equal(innerStep.view.targetVisible.id, secret.id, '影子内部观察者看到的 target 仍是内部节点');
      c.ok(JSON.stringify(innerStep.view).includes(secretLabel), '内部观察者路径应包含内部目标标签');
      c.ok(innerStep.view.items.some((i) => i.kind === 'boundary-cross' && i.mode === 'closed'), '内部视角应显示通往宿主的边界跨越标记');

      // composed=false：同一棵树在 shadow root 边界停止，宿主及外部监听器根本不进入本次路径。
      const runNonComposed = createRun(model, { type: 'recovery-click', composed: false, targetId: secret.id });
      runToEnd(runNonComposed);
      c.equal(runNonComposed.path[runNonComposed.path.length - 1].kind, 'shadow-root', 'non-composed 有效路径末端必须是 shadow root');
      c.ok(!runNonComposed.path.some((n) => n.id === host.id), 'non-composed 路径不得包含宿主');
      c.ok(!runNonComposed.entries.some((e) => e.node.id === host.id || e.node.id === page.id), 'non-composed 不得调度宿主/外部节点监听器');
      c.equal(runNonComposed.steps.some((s) => s.listener.name === 'closed-root-bubble'), true, 'shadow root 自身的监听器仍应收到事件');
      c.equal(runNonComposed.steps.some((s) => s.listener.name === 'host-outside-observer'), false, '宿主外部监听器不得执行');

      // 开放根对照：外部投影保留可展开的内部引用，但 target 同样重定向到宿主。
      const modelOpen = createModel();
      ensureDocument(modelOpen);
      const hostOpen = addElement(modelOpen, { parentId: 'doc', label: '开放宿主 #open-host' });
      const rootOpen = attachShadow(modelOpen, hostOpen.id, 'open', 'open-root');
      const openBtn = addElement(modelOpen, { parentId: rootOpen.id, tag: 'button', label: '开放内部按钮 open-btn' });
      addListener(modelOpen, hostOpen.id, { name: 'open-host-listener', actions: [{ type: 'log' }] });
      const runOpen = createRun(modelOpen, { type: 'open-click', composed: true, targetId: openBtn.id });
      runToEnd(runOpen);
      const openHostStep = runOpen.steps.find((s) => s.listener.name === 'open-host-listener');
      c.equal(openHostStep.view.targetVisible.id, hostOpen.id, 'open 根外部观察者 target 也重定向为宿主');
      c.ok(openHostStep.view.items.some((i) => i.kind === 'boundary-open' && Array.isArray(i.hiddenNodes) && i.hiddenNodes.length >= 1), 'open 边界项携带可展开的内部节点引用');

      // 模型序列化（供 Go 会话服务保存工作区）为纯 JSON 且可往返。
      const json = JSON.stringify(modelToJSON(model));
      const parsed = JSON.parse(json);
      c.ok(parsed.nodes.length >= 6, '序列化工作区包含全部节点（document/page/host/shadow-root/wrap/目标）');
      c.ok(Array.isArray(parsed.listeners[secret.id]), '序列化包含目标节点监听器');
    },
  },
];

// 允许直接 `node test/checks.mjs` 运行（run-checks 以 worker 方式导入本文件）。
const invokedDirectly = process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href;
if (invokedDirectly) {
  let failed = 0;
  for (const group of checks) {
    let assertions = 0;
    const c = {
      equal(a, b, msg) {
        assert.deepEqual(a, b, msg);
        assertions += 1;
      },
      ok(v, msg) {
        assert.ok(v, msg);
        assertions += 1;
      },
    };
    try {
      await group.run(c);
      console.log(`CHECK_GROUP_OK ${group.name} assertions=${assertions}`);
    } catch (e) {
      failed += 1;
      console.error(`CHECK_GROUP_FAIL ${group.name}`, e);
    }
  }
  process.exit(failed ? 1 : 0);
}
