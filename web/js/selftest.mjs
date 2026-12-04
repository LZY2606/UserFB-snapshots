// selftest.mjs — 真实浏览器内的自主冒烟自检。
// 仅在 index.html#selftest 时由 app.mjs 动态导入；它直接驱动与面板相同的
// 核心 + 场景数据，把 PASS/FAIL 报告写入 #selftest-report，便于无头浏览器
// `--dump-dom` 核对（本仓库的 test/checks.mjs 才是正式检查入口）。

import { createOrchestrator, createScriptedEnv, planCaseInput } from './viewport-core.mjs';
import { SCENARIO_LIST, MERGE_PAIR } from './sim-scenarios.mjs';

export function runSelfTest() {
  const lines = [];
  let failures = 0;
  const check = (name, cond, extra = '') => {
    lines.push(`${cond ? 'PASS' : 'FAIL'}  ${name}${extra ? `  :: ${extra}` : ''}`);
    if (!cond) failures += 1;
  };

  // 0. 应用装配状态（app.mjs 先于本模块执行 initApp）
  const boot = window.__vpBoot || { ready: false, error: 'missing boot marker' };
  check('app.initApp 未抛错', boot.ready === true, boot.error || '');
  check('核心版本标记存在', typeof window.__vpCoreVersion === 'string', window.__vpCoreVersion || '');

  // 1. materials/cases.json 的 normal 数值
  const plan = planCaseInput({ caret_bottom: 480, visible_bottom: 450, inner_remaining: 20 });
  check('normal 内层增量=20', plan.innerDelta === 20, `inner=${plan.innerDelta}`);
  check('normal 外层增量=10', plan.outerDelta === 10, `outer=${plan.outerDelta}`);
  check('normal 最终光标底边=450', Math.abs(plan.caretAfter.bottom - 450) < 1e-9, `after=${plan.caretAfter.bottom}`);
  check('normal 完全显露', plan.revealed === true && plan.unmet === 0);

  // 2. 面板四个重放场景全部能跑通共享编排器，且坐标自洽
  for (const scenario of SCENARIO_LIST) {
    const env = createScriptedEnv(scenario);
    const orch = createOrchestrator({ env, scheduleFlush: (fn) => fn(), now: () => 0 });
    const trace = orch.request(scenario.reason) || orch.lastTrace;
    const t = orch.lastTrace;
    const boundary = t.safeRect.bottom;
    const ok =
      t.plan &&
      Number.isFinite(t.plan.needed) &&
      t.caretAfter &&
      t.caretAfter.bottom <= boundary + 1e-6 + (t.plan.unmet > 0 ? 0 : 0) &&
      (t.plan.unmet === 0 || t.outcome === 'unmet-capacity');
    check(`场景 ${scenario.name} 规划自洽`, ok === true,
      `need=${t.plan?.needed} writes=[${(t.writes || []).map((w) => `${w.id}:${w.delta}`).join(',') || 'none'}] caretAfterB=${t.caretAfter?.bottom?.toFixed(1)} safeB=${boundary.toFixed(1)}`);
  }

  // 3. counterexample 合并：同一帧两个事件 + 焦点 a->b，只 flush 一次且用 b
  {
    const env = createScriptedEnv(MERGE_PAIR.first);
    const frames = [];
    const orch = createOrchestrator({ env, scheduleFlush: (fn) => frames.push(fn), now: () => 1 });
    orch.request(MERGE_PAIR.first.reason);
    env.load(MERGE_PAIR.latest);
    orch.request(MERGE_PAIR.latest.reason, { queued: ['keyboard-resize', 'toolbar-resize'] });
    check('合并队列只有 1 个帧任务', frames.length === 1, `frames=${frames.length}`);
    frames.forEach((fn) => fn());
    check('合并后只执行 1 次调整', orch.flushCount === 1, `flushCount=${orch.flushCount}`);
    const t = orch.lastTrace;
    check('合并轨迹使用最新焦点 b', t.targetId === MERGE_PAIR.latest.target.id, `target=${t.targetId}`);
    check('b 计划内层增量=12', t.plan.innerDelta === 12, `inner=${t.plan.innerDelta}`);
    check('b 计划外层增量=0', t.plan.outerDelta === 0, `outer=${t.plan.outerDelta}`);
    check('环境只收到一次滚动写入', env.writeLog.length === 1, `writes=${env.writeLog.length}`);
    check('b 光标最终=450', Math.abs(t.caretAfter.bottom - 450) < 1e-6, `after=${t.caretAfter.bottom}`);
  }

  // 4. recovery：工具栏收缩且光标已可见 -> 零写入
  {
    const scenario = SCENARIO_LIST.find((s) => s.name === 'toolbar-collapse');
    const env = createScriptedEnv(scenario);
    const orch = createOrchestrator({ env, scheduleFlush: (fn) => fn(), now: () => 2 });
    orch.request('resize:toolbar-hide');
    const t = orch.lastTrace;
    check('recovery needed=0', t.plan.needed === 0, `needed=${t.plan.needed}`);
    check('recovery 零滚动写入', t.writes.length === 0, `writes=${t.writes.length}`);
    check('recovery adjusted=false', t.adjusted === false && t.outcome === 'already-visible');
  }

  // 5. 真实浏览器 API 面（在无头 Chrome 中也应存在 visualViewport）
  check('window.visualViewport 存在', typeof window.visualViewport === 'object' && window.visualViewport !== null,
    window.visualViewport ? `${window.visualViewport.width}x${window.visualViewport.height}` : 'undefined');
  check('DOM 包含应用骨架', !!document.querySelector('#pageScroll') && !!document.querySelector('#formScroll') && !!document.querySelector('#actionBar') && !!document.querySelector('#vpPanel'));

  const report = document.getElementById('selftest-report');
  const summary = `SELFTEST ${failures === 0 ? 'ALL_PASS' : 'HAS_FAILURES'} checks=${lines.length} failures=${failures} core=${window.__vpCoreVersion || '?'}\n`;
  report.hidden = false;
  report.textContent = summary + lines.join('\n') + '\n';
  document.title = failures === 0 ? 'SELFTEST_ALL_PASS' : 'SELFTEST_FAILURE';
  return { failures, lines };
}
