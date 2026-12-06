// test/checks.mjs
//
// 强制检查入口（node task_support/run-checks.mjs）。
// 三组用例 normal / counterexample / recovery 全部调用仓库内的真实实现：
//   web/js/viewport-engine.mjs —— 观测换算、内层优先滚动计划、帧合并、锚点
//   web/js/viewport-model.mjs  —— 键盘/工具栏/旋转/安全区重放模型
// 引擎不依赖 DOM，因此可在 Node 中直接运行；界面级演示见 test/browser-demo.mjs。

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import {
  SOURCE, Scheduler, AnchorTracker, createManualFrame,
  buildObservation, computeScrollPlan, r3,
} from '../web/js/viewport-engine.mjs';
import { ViewportModel, DEVICE_PRESETS } from '../web/js/viewport-model.mjs';

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, '..');
const cases = JSON.parse(fs.readFileSync(path.join(root, 'materials/cases.json'), 'utf8')).cases;
const caseInput = (name) => cases.find((x) => x.name === name).input;

// 交付物齐全性（界面演示脚本与 Go 服务也是交付的一部分）
function assertDeliverables(c) {
  for (const rel of [
    'web/index.html', 'web/styles.css', 'web/js/app-shell.mjs',
    'web/js/viewport-engine.mjs', 'web/js/viewport-model.mjs',
    'main.go', 'go.mod', 'test/browser-demo.mjs',
  ]) {
    c.ok(fs.existsSync(path.join(root, rel)), '交付物存在: ' + rel);
  }
  // 真实浏览器演示步骤必须覆盖：CDP 驱动、界面聚焦/重放操作、sim 与 real 双通道
  const demo = fs.readFileSync(path.join(root, 'test/browser-demo.mjs'), 'utf8');
  for (const token of [
    'remote-debugging-pipe', 'Page.navigate', 'focusField',
    "replay('keyboard-open')", "setMode('real')", 'visualViewport',
    'BROWSER_DEMO_OK',
  ]) {
    c.ok(demo.includes(token), '浏览器演示包含步骤: ' + token);
  }
  // 页面壳必须包含题目要求的四类结构
  const html = fs.readFileSync(path.join(root, 'web/index.html'), 'utf8');
  for (const id of ['toolbar', 'scroller', 'form-scroll', 'actionbar', 'panel', 'keyboard-overlay']) {
    c.ok(html.includes('id="' + id + '"'), '页面结构存在: #' + id);
  }
}

export const checks = [
  // ---------------------------------------------------------------- normal
  {
    name: 'normal',
    async run(c) {
      assertDeliverables(c);
      const input = caseInput('normal'); // caret_bottom 480 / visible_bottom 450 / inner_remaining 20

      // 用真实的观测换算函数构造可见矩形：键盘压缩可视视口，底部操作条再遮挡一截，
      // 使 visible.bottom 恰为 450（布局视口 CSS 像素坐标）。
      const obs = buildObservation({
        source: SOURCE.SIM,
        layoutWidth: 390,
        layoutHeight: 844,
        visual: { offsetLeft: 0, offsetTop: 0, width: 390, height: 506, scale: 1 },
        safe: { top: 0, right: 0, bottom: 0, left: 0 },
        toolbarHeight: 0,
        barHeight: 56, // 506 - 56 = 450
      });
      c.equal(obs.source, 'sim', '面板重放产生的观测必须标记为模拟 sim');
      c.equal(obs.visible.bottom, input.visible_bottom, '可见矩形底边应为 450');

      const caret = { top: 460, bottom: input.caret_bottom, left: 12, right: 378 };
      const inner = { scrollTop: 0, clientHeight: 260, scrollHeight: 280 }; // 剩余可滚 20
      const outer = { scrollTop: 0, clientHeight: 600, scrollHeight: 1200 };

      const plan = computeScrollPlan({ caret, inner, outer, observation: obs, margin: 0 });

      // 材料预期：先内层滚 20，再外层滚 10，最终光标可见
      c.equal(plan.needed, 30, '光标底边超出可见底边 30px');
      c.equal(plan.capacityInner, input.inner_remaining, '内层余量 20px');
      c.equal(plan.deltaInner, 20, '内层先消费 20px');
      c.equal(plan.deltaOuter, 10, '内层余量不足，剩余 10px 传给外层');
      c.equal(plan.total, 30, '总位移 30px');
      c.equal(plan.caretAfter.bottom, 450, '调整后光标底边落到可见底边');
      c.equal(plan.satisfied, true, '最终光标矩形留在可见区域内，操作条未遮挡');
      c.ok(plan.reason.startsWith('inner-then-outer'), '原因标记为内层优先、余量外传');

      // 同一几何经完整 ViewportModel 重放键盘事件也应得到一致的可见矩形，且标记 sim
      const model = new ViewportModel(DEVICE_PRESETS.phonePortrait);
      model.reset();
      const rec = model.apply({ type: 'keyboard', height: 300 });
      c.equal(rec.source, SOURCE.SIM, '模型事件记录标记模拟来源');
      const obs2 = model.observe();
      c.equal(obs2.source, 'sim', '模型观测来源为 sim，不能冒称真实设备结果');
      c.ok(obs2.visible.height > 0 && obs2.visible.bottom < obs2.layout.height,
        '键盘弹出后可见矩形被压缩到布局视口内部');

      // 同几何的“真实”通道观测：数值一致，仅来源标记不同
      const realObs = buildObservation({
        source: SOURCE.REAL,
        layoutWidth: 390,
        layoutHeight: 844,
        visual: { offsetLeft: 0, offsetTop: 0, width: 390, height: 506, scale: 1 },
        safe: { top: 0, right: 0, bottom: 0, left: 0 },
        toolbarHeight: 0,
        barHeight: 56,
      });
      c.equal(realObs.source, 'real', 'visualViewport 通道必须标记 real');
      c.equal(realObs.visible.bottom, obs.visible.bottom, '两种来源同几何下坐标一致');
    },
  },

  // ------------------------------------------------------ counterexample
  {
    name: 'counterexample',
    async run(c) {
      const input = caseInput('counterexample'); // queued: keyboard-resize, toolbar-resize; latest caret b
      c.equal(input.queued_events.join(','), 'keyboard-resize,toolbar-resize');

      const frame = createManualFrame();
      const sched = new Scheduler(frame);
      const model = new ViewportModel();

      // 先前焦点 A 的调整已经留下滚动位置（旧补偿的“现场”）
      const inner = { scrollTop: 5, clientHeight: 260, scrollHeight: 560 };
      const outer = { scrollTop: 7, clientHeight: 600, scrollHeight: 1200 };
      const caretA = { top: 300, bottom: 330, left: 12, right: 378 };
      const caretB = { top: 560, bottom: 590, left: 12, right: 378 }; // 最新焦点 b
      const planFor = (obs, caret) => computeScrollPlan({ caret, inner, outer, observation: obs, margin: 0 });

      // 第一个事件入队后，基于旧视口/旧焦点产生过一次“过期计划”
      model.apply({ type: 'keyboard', height: 300 });
      const staleObs = model.observe();
      const stalePlan = planFor(staleObs, caretA);

      // 第二个事件到达：工具栏收缩，视口几何再次变化
      model.apply({ type: 'toolbar', toolbarHeight: 36, collapsed: true, grow: 0 });
      const latestObs = model.observe();

      // 两次 schedule 合并到同一帧：第一个任务携带过期数据，必须被第二个任务取代
      let executed = null;
      sched.schedule(() => { executed = stalePlan; });          // 过期任务
      sched.schedule(() => { executed = planFor(latestObs, caretB); }); // 最新任务
      c.equal(sched.runs, 0, '帧刷新前不执行任何调整');
      c.equal(sched.coalesced, 1, '第二次调度被合并计数');

      frame.flush();
      c.equal(sched.runs, 1, '连续事件只触发一次基于最新布局的调整');

      const expected = planFor(latestObs, caretB);
      c.equal(executed.needed, expected.needed, '位移按最新视口与焦点 b 重新计算');
      c.equal(executed.deltaInner, expected.deltaInner, '内层位移与最新计划一致');
      c.equal(executed.deltaOuter, expected.deltaOuter, '外层位移与最新计划一致');
      c.equal(executed.total, expected.needed, '总位移等于最新需要量，不含任何旧补偿');
      c.ok(executed.needed !== stalePlan.needed, '过期计划（旧视口+焦点a）与最新计划确实不同');
      c.equal(executed.inner.from, 5, '计划从当前真实滚动位置出发，而非从零或累加历史值');

      // 落地执行后，对同一最新状态再算一次：幂等，位移为 0，证明没有重复累加。
      // 内层/外层滚动都会让内容相对布局视口上移，模拟 DOM 中 getBoundingClientRect 的变化。
      inner.scrollTop = expected.inner.to;
      outer.scrollTop = expected.outer.to;
      const movedCaretB = {
        top: r3(caretB.top - expected.total),
        bottom: r3(caretB.bottom - expected.total),
        left: caretB.left, right: caretB.right,
      };
      const again = computeScrollPlan({ caret: movedCaretB, inner, outer, observation: latestObs, margin: 0 });
      c.equal(again.deltaInner, 0, '重复调整内层增量为 0');
      c.equal(again.deltaOuter, 0, '重复调整外层增量为 0');
      c.equal(again.total, 0, '旧补偿不会被重复累加');

      // 事件溯源：模型保留两条带前后几何与增量的记录，可供核对
      c.equal(model.events.length, 2, '键盘与工具栏两次事件均留痕');
      c.equal(model.events[0].type, 'keyboard');
      c.equal(model.events[1].type, 'toolbar');
      c.ok(model.events[1].delta.toolbarHeight !== 0, '工具栏事件记录了高度增量');
    },
  },

  // ------------------------------------------------------------- recovery
  {
    name: 'recovery',
    async run(c) {
      const input = caseInput('recovery'); // caret_visible true / resize_only toolbar-hide
      c.equal(input.caret_visible, true);

      const model = new ViewportModel();
      model.apply({ type: 'keyboard', height: 300 });
      model.apply({ type: 'toolbar', toolbarHeight: 36, collapsed: true, grow: 0 });
      const obs = model.observe();

      // 光标矩形已完全位于可见矩形内
      const caret = { top: 120, bottom: 160, left: 12, right: 378 };
      c.ok(caret.top >= obs.visible.top && caret.bottom <= obs.visible.bottom,
        '前置条件：光标当前可见');
      const inner = { scrollTop: 14, clientHeight: 260, scrollHeight: 560 };
      const outer = { scrollTop: 40, clientHeight: 600, scrollHeight: 1200 };

      const plan = computeScrollPlan({ caret, inner, outer, observation: obs, margin: 0 });
      c.equal(plan.needed, 0, '已可见时需要量为 0');
      c.equal(plan.reason, 'already-visible', '原因标记为已可见');
      c.equal(plan.deltaInner, 0, '不无故滚动内层');
      c.equal(plan.deltaOuter, 0, '不无故滚动外层');

      // 仅发生工具栏收起类 resize，焦点不变、光标仍可见：依然零滚动
      model.apply({ type: 'toolbar', toolbarHeight: 52, collapsed: false, grow: 0 });
      const obsAfterResize = model.observe();
      const plan2 = computeScrollPlan({ caret, inner, outer, observation: obsAfterResize, margin: 0 });
      c.equal(plan2.total, 0, 'resize-only 且控件仍可见时不产生滚动');
      c.equal(plan2.reason, 'already-visible');

      // 阅读锚点恢复：外层曾为键盘让位移 10px，键盘收起后应回滚而不重遮光标
      const anchors = new AnchorTracker();
      anchors.capture({ id: 'anchor-h1', outerScrollTop: 40, viewportTop: 120 });
      const visible = obsAfterResize.visible;
      const caretAfter = { top: 400, bottom: 440, left: 12, right: 378 };
      const restore = anchors.restorePlan(10, caretAfter, visible);
      c.equal(restore.blocked, false, '回滚不会重遮光标时允许恢复锚点');
      c.equal(restore.restore, -10, '外层回滚增量 -10px');
      c.equal(restore.drift, 0, '锚点无漂移');

      // 恢复受阻分支：若回滚会把光标推回遮挡区，则光标优先，如实记录漂移
      const lowCaret = { top: visible.bottom - 18, bottom: visible.bottom + 2, left: 12, right: 378 };
      const blocked = anchors.restorePlan(10, lowCaret, visible);
      c.equal(blocked.blocked, true, '回滚会重遮光标时阻止恢复');
      c.equal(blocked.restore, 0, '不执行回滚');
      c.ok(blocked.drift !== 0, '如实记录锚点漂移量');
      c.ok(blocked.anchor && blocked.anchor.id === 'anchor-h1', '保留原始锚点信息供核对');
    },
  },
];
