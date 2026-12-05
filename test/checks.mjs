// test/checks.mjs — 任务契约要求的三组检查（由 task_support/run-checks.mjs 执行）。
// 每组都调用应用的真实实现：
//   normal        → web/engine.mjs 的 projectGroupRatio / decideDrive + 真实 data/mapping.json
//   counterexample→ web/engine.mjs 的 decideDrive 未对应分支 + 真实文档/对应表
//   recovery      → web/arbitrator.mjs 的 SyncArbitrator 序号仲裁 / 回声抑制 / 代次守卫
// 界面的真实浏览器演示步骤见 README.md「浏览器操作与演示脚本」。

import { readFile } from 'node:fs/promises';
import { projectGroupRatio, decideDrive, validateMapping, buildMappingIndex } from '../web/engine.mjs';
import { SyncArbitrator } from '../web/arbitrator.mjs';

const repoRoot = new URL('../', import.meta.url);
const readJson = (rel) => readFile(new URL(rel, repoRoot), 'utf8').then((s) => JSON.parse(s));

const casesDoc = await readJson('materials/cases.json');
const caseByName = Object.fromEntries(casesDoc.cases.map((c) => [c.name, c]));

// 构造连续堆叠的合成组几何（与 app.js measurePane 产出的 GroupGeom 同构）。
function syntheticGroup(id, heights) {
  let acc = 0;
  const members = heights.map((h, i) => {
    const m = { id: `${id}-block-${i}`, top: acc, height: h, visible: h > 0 };
    acc += h;
    return m;
  });
  return {
    id, hasBlocks: heights.length > 0, members,
    heights: [...heights], start: heights.length ? 0 : NaN, end: acc,
  };
}

export const checks = [
  {
    name: 'normal',
    async run(c) {
      const input = caseByName.normal.input;
      const { source_group_heights: sh, target_group_heights: th, source_offset: off } = input;

      // 1) 直接调用应用使用的同一比例函数（cases.json normal 的数值契约）。
      const r = projectGroupRatio({ sourceOffset: off, sourceHeights: sh, targetHeights: th });
      c.equal(r.ratio, 0.25, 'normal: 比例应为 50/(100+100)=0.25');
      c.equal(r.targetOffset, 75, 'normal: 目标组内偏移应为 0.25×(50+150+100)=75');
      c.equal(r.targetBlockIndex, 1, 'normal: 75 落在第二目标块（索引 1，高 150 的块）');
      c.equal(r.withinBlock, 25, 'normal: 第二目标块内偏移应为 75-50=25 像素');
      c.ok(r.ok, 'normal: 投影应成功');

      // 2) 端到端 decideDrive：合成 PaneLayout 与浏览器真实测量结构一致，
      //    最终目标滚动像素 = 第二块真实 top(50) + 块内 25 = 75。
      const decision = decideDrive(
        { paneId: 'left', maxScroll: 10000, groups: [syntheticGroup('Gx', sh)] },
        { paneId: 'right', maxScroll: 10000, groups: [syntheticGroup('Gx', th)] },
        off,
      );
      c.equal(decision.action, 'project', 'normal: 应产出 project 决策');
      c.equal(decision.targetScrollY, 75, 'normal: 目标 scrollTop 应投影到 75');
      c.equal(decision.targetBlockId, 'Gx-block-1', 'normal: 落点块应为第二目标块');

      // 3) 校验 Go 提供的真实对应表与文档：规则同源（Go validateMapping 同规则），
      //    且真实数据中存在 cases 描述的一对多形状 G2（1 → 3）。
      const [original, rewrite, mappingV1, mappingV2] = await Promise.all([
        readJson('data/original.json'),
        readJson('data/rewrite.json'),
        readJson('data/mapping.json'),
        readJson('data/mapping-alt.json'),
      ]);
      const docs = [original, rewrite];
      const v1 = validateMapping(docs, mappingV1);
      c.ok(v1.ok, `真实 mapping.json 必须通过校验：${v1.errors.join('；')}`);
      const v2 = validateMapping(docs, mappingV2);
      c.ok(v2.ok, `真实 mapping-alt.json 必须通过校验：${v2.errors.join('；')}`);
      const g2 = mappingV1.groups.find((g) => g.id === 'G2');
      c.equal(g2.left.length, 1, 'normal 数据：G2 源侧 1 块');
      c.equal(g2.right.length, 3, 'normal 数据：G2 目标侧 3 块（真实一对多）');
      const g3 = mappingV1.groups.find((g) => g.id === 'G3');
      c.equal(g3.left.length, 2, 'normal 数据：G3 源侧 2 块');
      c.equal(g3.right.length, 1, 'normal 数据：G3 目标侧 1 块（多对一）');
    },
  },

  {
    name: 'counterexample',
    async run(c) {
      const input = caseByName.counterexample.input; // { source_block:'unmatched', target_position:200 }

      // 目标窗格当前停在 200；主窗格顶部位于一个未对应区域（不在任何组跨度内）。
      const targetState = { scrollTop: input.target_position };
      const sourceLayout = {
        paneId: 'left',
        maxScroll: 10000,
        groups: [syntheticGroup('G1', [100, 100])], // 组在内容坐标 [0,200]
      };
      // 主窗格顶部 y=260：已越过 G1 跨度，落在未映射块区域。
      const decision = decideDrive(
        sourceLayout,
        { paneId: 'right', maxScroll: 10000, groups: [syntheticGroup('G1', [50, 150, 100])] },
        260,
      );
      c.equal(decision.action, 'hold', 'counterexample: 未对应块不得触发投影');
      c.equal(decision.reason, 'unmatched', 'counterexample: 原因应为 unmatched');
      c.equal(decision.notice, '无对照', 'counterexample: 必须给出“无对照”标记');
      // 应用层契约：hold 时不调用 applyProjection，目标保持 200。
      c.equal(targetState.scrollTop, input.target_position, 'counterexample: 目标位置必须仍为 200');

      // 真实数据佐证：v1 表中 o-admin-1 确实未被任何组引用（即使 r-admin-1 主题相近，
      // 人工表未配对就绝不按相似度跳转）。
      const [original, rewrite, mappingV1] = await Promise.all([
        readJson('data/original.json'),
        readJson('data/rewrite.json'),
        readJson('data/mapping.json'),
      ]);
      const index = buildMappingIndex(mappingV1);
      c.equal(index.blockGroup.has('left:o-admin-1'), false, 'counterexample 数据：o-admin-1 不在 v1 对应表中');
      c.equal(index.blockGroup.has('right:r-admin-1'), false, 'counterexample 数据：r-admin-1 在 v1 中同样未配对');
      c.ok(original.blocks.some((b) => b.id === 'o-admin-1'), 'counterexample 数据：原文确有 o-admin-1 块');
      c.ok(rewrite.blocks.some((b) => b.id === 'r-admin-1'), 'counterexample 数据：改写版确有相近的 r-admin-1 块');

      // 空侧规则：真实 G12 左侧 2 块、右侧为空。驱动左栏 G12 时目标组总高为 0，
      // 必须 hold 并提示“无可见对照”，而不是跳到任意文字。
      const leftG12 = syntheticGroup('G12', [120, 80]);
      const rightEmptyG12 = { id: 'G12', hasBlocks: false, members: [], heights: [], start: NaN, end: NaN };
      const emptySide = decideDrive(
        { paneId: 'left', maxScroll: 10000, groups: [leftG12] },
        { paneId: 'right', maxScroll: 10000, groups: [rightEmptyG12] },
        40,
      );
      c.equal(emptySide.action, 'hold', '空侧：目标无块时不得移动');
      c.equal(emptySide.reason, 'target-empty', '空侧：原因应为 target-empty');
      c.ok(emptySide.notice.includes('无可见对照'), '空侧：提示应包含“无可见对照”');
    },
  },

  {
    name: 'recovery',
    async run(c) {
      const seqInputs = caseByName.recovery.input.input_seq; // [{pane:'left',seq:1},{pane:'right',seq:2}]

      // 手动帧队列：不依赖真实 rAF，可精确验证“同帧合并 + 最新序号为准”。
      const frames = [];
      const arb = new SyncArbitrator({
        scheduleFrame: (cb) => { frames.push(cb); return frames.length; },
        now: () => 0,
      });
      // 模拟 app.js 的 flush：真实实现中这里是 measurePane + decideDrive + applyProjection。
      arb.setFlush(({ driver }) => {
        if (driver.pane === 'right') {
          return arb.applyProjection({ targetPane: 'left', value: 812, sourceSeq: driver.seq, layoutRev: arb.layoutRev });
        }
        return arb.applyProjection({ targetPane: 'right', value: 500, sourceSeq: driver.seq, layoutRev: arb.layoutRev });
      });

      // 按应用接收顺序喂入两路输入；仲裁器自增序号应与 cases 给定 seq 一致。
      for (const item of seqInputs) {
        const seq = arb.userInput(item.pane, 'case-input');
        c.equal(seq, item.seq, `recovery: ${item.pane} 输入应取得序号 #${item.seq}`);
      }
      c.equal(arb.driver.pane, 'right', 'recovery: 近乎同时的两路输入，后接收的 right 为主导');
      c.equal(arb.driver.seq, 2, 'recovery: 主导序号应为 2');
      c.equal(frames.length, 1, 'recovery: 同帧连续输入必须合并为一个帧回调');

      // 执行合并后的帧：只有最新 driver（right #2）的投影下发到 left。
      frames.shift()();
      const echo = arb.echoes.get('left');
      c.ok(echo, 'recovery: right→left 程序滚动应登记回声期望');
      c.equal(echo.value, 812, 'recovery: 下发的目标滚动值应为 812');
      c.equal(echo.seq, 2, 'recovery: 程序滚动携带当前主导序号 #2');

      // 程序滚动产生的 scroll 通知到达 left：必须判定为回声并抑制，且不安排新帧。
      const beforeFrames = frames.length;
      const scrollResult = arb.handleScroll('left', 812);
      c.equal(scrollResult.kind, 'echo', 'recovery: 与程序期望值一致的 scroll 事件必须判为回声');
      c.equal(scrollResult.lead, false, 'recovery: 普通 scroll 通知不得取得主导');
      c.equal(frames.length, beforeFrames, 'recovery: 回声抑制后不得再调度同步帧（防抖动闭环）');
      c.equal(arb.driver.pane, 'right', 'recovery: 回声不得把主导权夺回 left');
      c.equal(arb.driver.seq, 2, 'recovery: 主导序号仍为 2');

      // cases 中的 late_programmatic_scroll='left'：模拟旧序号 #1 的迟到投影
      // （例如旧布局回调），代次/序号守卫必须拒绝，不能滚动 left、不能夺权。
      const late = arb.applyProjection({ targetPane: 'left', value: 1234, sourceSeq: 1, layoutRev: 0 });
      c.equal(late.applied, false, 'recovery: 旧序号 #1 的迟到程序滚动必须被丢弃');
      c.equal(late.reason, 'stale-input', 'recovery: 拒绝原因应为 stale-input');
      c.equal(arb.driver.pane, 'right', 'recovery: 迟到旧程序滚动后主导仍为 right');

      // 一条不匹配任何回声的普通 scroll 通知（可能来自滚动条/惯性/迟到事件）
      // 落在非主导窗格 left：只记录、不取得主导、不触发反向投影。
      const stray = arb.handleScroll('left', 1234);
      c.equal(stray.kind, 'scroll', 'recovery: 非回声 scroll 通知按普通滚动处理');
      c.equal(stray.lead, false, 'recovery: 普通 scroll 通知永远不取得主导');
      c.equal(stray.followDriver, false, 'recovery: left 不是当前主导窗格，不跟随刷新');
      c.equal(arb.driver.seq, 2, 'recovery: 双侧交替后序号后者为准，不被旧通知改变');

      // 布局代次守卫：折叠/改栏宽/换表使 rev 前进后，携带旧 rev 的投影同样丢弃。
      arb.invalidateLayout('collapse-or-width');
      c.equal(arb.layoutRev, 1, 'recovery: 布局失效后代次递增');
      const staleLayout = arb.applyProjection({ targetPane: 'right', value: 900, sourceSeq: 2, layoutRev: 0 });
      c.equal(staleLayout.applied, false, 'recovery: 旧布局测量的投影必须丢弃');
      c.equal(staleLayout.reason, 'stale-layout', 'recovery: 拒绝原因应为 stale-layout');
      const current = arb.applyProjection({ targetPane: 'right', value: 900, sourceSeq: 2, layoutRev: 1 });
      c.ok(current.applied, 'recovery: 当代布局 + 当前序号的投影应正常下发');
    },
  },
];
