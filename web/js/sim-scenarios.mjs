// sim-scenarios.mjs
// 显式视口模型面板的重放脚本。每个脚本是一份完整的「最新布局快照」，
// 坐标全部是布局视口 CSS 逻辑像素，并且与 test/checks.mjs 的三组用例对齐：
//   keyboard-open        -> materials/cases.json normal（480/450/内层余量20）
//   toolbar-collapse     -> materials/cases.json recovery（已可见 + 工具栏收缩）
//   rotate-landscape     -> 屏幕旋转 + 左右安全区
//   safe-area-notch      -> 安全区变化（刘海顶部 + Home 指示条底部）
//   merge-a / merge-b    -> counterexample 连续事件合并演示（旧焦点 a -> 最新焦点 b）

import { computeSafeRect, deriveBars } from './viewport-core.mjs';

const PORTRAIT = { width: 390, height: 844 };

function makeScript(def) {
  const model = {
    layout: { ...PORTRAIT, ...(def.layout || {}) },
    visual: { offsetLeft: 0, offsetTop: 0, width: PORTRAIT.width, height: PORTRAIT.height, scale: 1, ...(def.visual || {}) },
    safe: { top: 0, right: 0, bottom: 0, left: 0, ...(def.safe || {}) },
    toolbarH: def.toolbarH ?? 56,
    actionBarH: def.actionBarH ?? 64,
    keyboardH: def.keyboardH ?? 0,
  };
  const bars = deriveBars(model);
  const safeRect = def.safeRect || computeSafeRect(model, bars);
  return {
    name: def.name,
    label: def.label,
    reason: def.reason,
    source: 'sim:replay',
    model,
    bars,
    safeRect,
    target: { kind: 'caret', id: def.targetId || 'f-note', rect: { ...def.caret } },
    caretRect: { ...def.caret },
    chain: def.chain.map((n) => ({ ...n })),
    note: def.note || '',
  };
}

export const SCENARIOS = {
  // normal 用例的面板版本：光标底边 480，安全底 450，需位移 30；
  // 内层 formScroll 已滚到 540/560，只剩 20 余量；外层 pageScroll 补 10。
  'keyboard-open': makeScript({
    name: 'keyboard-open',
    label: '键盘弹出',
    reason: 'replay:keyboard-open',
    note: '键盘以覆盖方式收缩可视视口（visual.height=450，键盘高 394 为模型设定，可用滑块调整）',
    keyboardH: 394,
    visual: { width: 390, height: 450 },
    caret: { top: 460, bottom: 480, left: 16, right: 360 },
    chain: [
      { id: 'formScroll', scrollTop: 540, minScrollTop: 0, maxScrollTop: 560 },
      { id: 'pageScroll', scrollTop: 120, minScrollTop: 0, maxScrollTop: 1200 },
    ],
  }),

  // recovery 用例：工具栏收缩为 0，光标本来就在安全区内 -> needed=0，不写滚动。
  'toolbar-collapse': makeScript({
    name: 'toolbar-collapse',
    label: '工具栏收缩',
    reason: 'replay:toolbar-hide',
    note: '顶部固定工具栏收起（toolbarH 56 -> 0）；已可见控件不产生任何补偿，避免“整页多滚一次”',
    toolbarH: 0,
    caret: { top: 120, bottom: 140, left: 16, right: 300 },
    chain: [
      { id: 'formScroll', scrollTop: 100, minScrollTop: 0, maxScrollTop: 560 },
      { id: 'pageScroll', scrollTop: 60, minScrollTop: 0, maxScrollTop: 1200 },
    ],
  }),

  // 旋转到横屏：布局 844x390，左右安全区 44（刘海/圆角），底部安全区 21；
  // 操作条顶边 305，光标底边 320 越界 15；内层只剩 10，外层补 5。
  'rotate-landscape': makeScript({
    name: 'rotate-landscape',
    label: '屏幕旋转',
    reason: 'replay:orientation-change',
    layout: { width: 844, height: 390 },
    visual: { width: 844, height: 390 },
    safe: { top: 0, right: 44, bottom: 21, left: 44 },
    caret: { top: 300, bottom: 320, left: 60, right: 520 },
    chain: [
      { id: 'formScroll', scrollTop: 550, minScrollTop: 0, maxScrollTop: 560 },
      { id: 'pageScroll', scrollTop: 40, minScrollTop: 0, maxScrollTop: 900 },
    ],
    note: '横屏坐标整体交换；安全区左右 inset 参与交集，位移仍按内层优先传播',
  }),

  // 安全区变化：竖屏刘海 top=47、Home 指示条 bottom=34；
  // 工具栏底边 103、操作条顶边 746；光标底边 760 越界 14，内层恰好有 14 余量。
  'safe-area-notch': makeScript({
    name: 'safe-area-notch',
    label: '安全区变化',
    reason: 'replay:safe-area-change',
    safe: { top: 47, right: 0, bottom: 34, left: 0 },
    caret: { top: 740, bottom: 760, left: 16, right: 360 },
    chain: [
      { id: 'formScroll', scrollTop: 546, minScrollTop: 0, maxScrollTop: 560 },
      { id: 'pageScroll', scrollTop: 200, minScrollTop: 0, maxScrollTop: 1200 },
    ],
    note: 'safe-area-inset 与固定条取交集：顶部边界由工具栏底边 103 决定，底部由操作条顶边 746 决定',
  }),
};

// 重置为干净的基线世界（无键盘、工具栏展开、无安全区 inset、焦点在中部且可见）。
export const RESET_SCRIPT = makeScript({
  name: 'reset-baseline',
  label: '重置',
  reason: 'replay:reset',
  caret: { top: 300, bottom: 322, left: 16, right: 360 },
  chain: [
    { id: 'formScroll', scrollTop: 0, minScrollTop: 0, maxScrollTop: 560 },
    { id: 'pageScroll', scrollTop: 0, minScrollTop: 0, maxScrollTop: 1200 },
  ],
  note: '基线：390x844，工具栏 56，操作条 64，无键盘与安全区 inset',
});

// counterexample 合并演示的两段快照：
//  first  —— keyboard-resize 事件到达时，最新焦点还是旧字段 a（越界 40）；
//  latest —— 同一帧内 toolbar-resize 到达且焦点已切到 b（越界仅 12）。
// 合并后只允许基于 latest(b) 计算一次：内层 +12，外层 0，绝不能先套 a 的
// 补偿（a 需要内层 20 + 外层 20）再叠加 b。
export const MERGE_PAIR = {
  first: makeScript({
    name: 'merge-a',
    label: '合并演示·旧焦点a',
    reason: 'burst:keyboard-resize',
    keyboardH: 394,
    visual: { width: 390, height: 450 },
    targetId: 'f-old-a',
    caret: { top: 470, bottom: 490, left: 16, right: 200 },
    chain: [
      { id: 'formScroll', scrollTop: 540, minScrollTop: 0, maxScrollTop: 560 },
      { id: 'pageScroll', scrollTop: 120, minScrollTop: 0, maxScrollTop: 1200 },
    ],
  }),
  latest: makeScript({
    name: 'merge-b',
    label: '合并演示·最新焦点b',
    reason: 'burst:toolbar-resize+focus-b',
    keyboardH: 394,
    visual: { width: 390, height: 450 },
    toolbarH: 40,
    targetId: 'f-new-b',
    caret: { top: 452, bottom: 462, left: 16, right: 360 },
    chain: [
      { id: 'formScroll', scrollTop: 540, minScrollTop: 0, maxScrollTop: 560 },
      { id: 'pageScroll', scrollTop: 120, minScrollTop: 0, maxScrollTop: 1200 },
    ],
  }),
};

export const SCENARIO_LIST = Object.values(SCENARIOS);
