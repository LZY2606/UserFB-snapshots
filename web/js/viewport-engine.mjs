// web/js/viewport-engine.mjs
//
// 视口锚定核心引擎：纯 ES 模块，不引用任何 DOM API，可直接在 Node 中导入测试。
// 统一坐标系：布局视口 CSS 逻辑像素（layout viewport CSS px）。
//
// 概念对照（见 materials/requirements.md）：
//   布局视口 layout viewport —— 决定文档尺寸与 fixed 元素的参照系；
//   可视视口 visual viewport —— 用户当前真正看得见的矩形（键盘/缩放/地址栏会改变它）；
//   观测 observation        —— 某一时刻可视视口、安全区、固定操作条交集后的可见矩形；
//   滚动计划 plan           —— 让光标矩形落进可见矩形所需的位移，内层优先、余量传外层。

export const SOURCE = Object.freeze({
  SIM: 'sim',   // 面板模拟观测：来自页面内的视口模型，不得冒称真实设备结果
  REAL: 'real', // 真实观测：来自浏览器 window.visualViewport
});

export const clamp = (v, min, max) => (v < min ? min : v > max ? max : v);

// 展示与断言用的三位小数归一化，避免 0.1+0.2 一类浮点噪声
export const r3 = (v) => Math.round(v * 1000) / 1000;

export function intersectRect(a, b) {
  const left = Math.max(a.left, b.left);
  const top = Math.max(a.top, b.top);
  const right = Math.min(a.right, b.right);
  const bottom = Math.min(a.bottom, b.bottom);
  return {
    left, top, right, bottom,
    width: Math.max(0, right - left),
    height: Math.max(0, bottom - top),
  };
}

/**
 * 把一次原始观测换算成布局视口坐标下的标准化结果。
 *
 * raw:
 *   source        SOURCE.SIM / SOURCE.REAL
 *   layoutWidth   布局视口宽（CSS px）
 *   layoutHeight  布局视口高（CSS px）
 *   visual        { offsetLeft, offsetTop, width, height, scale }  visualViewport 原始字段
 *   safe          { top, right, bottom, left } 安全区内嵌
 *   toolbarHeight 顶部固定工具栏高度（含其自身占位）
 *   barHeight     底部固定操作条高度
 */
export function buildObservation(raw) {
  const layout = { width: raw.layoutWidth, height: raw.layoutHeight };
  const v = raw.visual;
  const visual = {
    left: v.offsetLeft || 0,
    top: v.offsetTop || 0,
    width: v.width,
    height: v.height,
    scale: v.scale || 1,
    right: (v.offsetLeft || 0) + v.width,
    bottom: (v.offsetTop || 0) + v.height,
  };
  const safe = { top: 0, right: 0, bottom: 0, left: 0, ...(raw.safe || {}) };
  const toolbarHeight = raw.toolbarHeight || 0;
  const barHeight = raw.barHeight || 0;

  // 安全区矩形：布局视口四边内嵌后的矩形
  const safeRect = {
    left: safe.left,
    top: safe.top,
    right: layout.width - safe.right,
    bottom: layout.height - safe.bottom,
    width: layout.width - safe.left - safe.right,
    height: layout.height - safe.top - safe.bottom,
  };

  // 底部遮挡矩形：操作条 + 底部安全区，吸附在可视视口底边
  const occluder = {
    left: visual.left,
    right: visual.right,
    top: visual.bottom - barHeight - safe.bottom,
    bottom: visual.bottom,
    width: visual.width,
    height: barHeight + safe.bottom,
  };

  // 可见矩形 = 可视视口 ∩ 安全区，再去掉顶部工具栏与底部遮挡
  const visible = intersectRect(visual, safeRect);
  const topCut = visual.top + safe.top + toolbarHeight;
  visible.top = Math.max(visible.top, topCut);
  visible.bottom = Math.min(visible.bottom, occluder.top);
  visible.height = Math.max(0, visible.bottom - visible.top);
  visible.width = Math.max(0, visible.right - visible.left);

  return {
    source: raw.source,
    time: raw.time ?? Date.now(),
    scale: visual.scale,
    layout,
    visual,
    safe,
    toolbarHeight,
    barHeight,
    safeRect,
    occluder,
    visible,
    // 可视视口底边被操作条/安全区吃掉多少 px，便于核对
    occludedBottom: r3(visual.bottom - visible.bottom),
  };
}

/**
 * 计算一次性滚动计划。每次都从调用方给出的“当前”几何重新计算，
 * 不保存任何历史补偿，因此重复执行天然幂等，不会累加旧补偿。
 *
 * input:
 *   caret  { top, bottom, left, right } 焦点控件光标矩形（布局坐标）
 *   inner  { scrollTop, scrollHeight, clientHeight } 最内层可滚容器
 *   outer  { scrollTop, scrollHeight, clientHeight } 外层可滚容器（页面）
 *   visible 可见矩形（或直接传 observation）
 *   margin 光标与可见边缘保留的间距
 *
 * 返回：需要的总位移、内层/外层各自的位移、滚动前后位置、预测的光标位置与是否满足。
 */
export function computeScrollPlan(input) {
  const { caret, inner, outer, margin = 0 } = input;
  const visible = input.visible || input.observation.visible;
  const visTop = visible.top + margin;
  const visBottom = visible.bottom - margin;

  const visibleBefore =
    caret.top >= visTop && caret.bottom <= visBottom &&
    caret.left >= visible.left && caret.right <= visible.right;

  // 带符号位移：正数向下滚（内容上移），负数向上滚
  let needed = 0;
  if (caret.bottom > visBottom) needed = r3(caret.bottom - visBottom);
  else if (caret.top < visTop) needed = -r3(visTop - caret.top);

  const innerMax = Math.max(0, inner.scrollHeight - inner.clientHeight);
  const outerMax = Math.max(0, outer.scrollHeight - outer.clientHeight);

  let deltaInner = 0;
  let deltaOuter = 0;

  if (needed > 0) {
    // 内层先消费：只使用它当前滚动位置到下边界之间的余量
    deltaInner = Math.min(needed, Math.max(0, innerMax - inner.scrollTop));
    const rest = needed - deltaInner;
    // 内层余量不足，剩余量才传给外层
    deltaOuter = Math.min(rest, Math.max(0, outerMax - outer.scrollTop));
  } else if (needed < 0) {
    deltaInner = Math.max(needed, -inner.scrollTop);
    const rest = needed - deltaInner;
    deltaOuter = Math.max(rest, -outer.scrollTop);
  }

  const total = r3(deltaInner + deltaOuter);
  const caretAfter = {
    top: r3(caret.top - total),
    bottom: r3(caret.bottom - total),
    left: caret.left,
    right: caret.right,
  };
  const satisfied =
    caretAfter.top >= visTop &&
    caretAfter.bottom <= visBottom &&
    caretAfter.left >= visible.left &&
    caretAfter.right <= visible.right;

  let reason;
  if (needed === 0) reason = 'already-visible';
  else if (deltaOuter !== 0) reason = 'inner-then-outer';
  else reason = 'inner-only';
  if (!satisfied) reason += '-clamped';

  return {
    reason,
    needed,
    visibleBefore,
    margin,
    capacityInner: r3(innerMax - inner.scrollTop),
    capacityOuter: r3(outerMax - outer.scrollTop),
    deltaInner: r3(deltaInner),
    deltaOuter: r3(deltaOuter),
    total,
    inner: { from: inner.scrollTop, to: r3(clamp(inner.scrollTop + deltaInner, 0, innerMax)), max: innerMax },
    outer: { from: outer.scrollTop, to: r3(clamp(outer.scrollTop + deltaOuter, 0, outerMax)), max: outerMax },
    caretAfter,
    satisfied,
    visible,
  };
}

// ---- 帧调度：把连续 resize/scroll/焦点切换合并为一次基于最新布局的调整 ----

function defaultFrame() {
  return {
    request: (cb) => globalThis.requestAnimationFrame(cb),
    cancel: (id) => globalThis.cancelAnimationFrame(id),
  };
}

// 测试用手动帧：不依赖 rAF，由测试显式 flush
export function createManualFrame() {
  let cb = null;
  let handle = 0;
  return {
    request(fn) { cb = fn; return ++handle; },
    cancel() { cb = null; },
    flush() { if (cb) { const fn = cb; cb = null; fn(); } },
    get pending() { return cb !== null; },
  };
}

/**
 * 合并调度器。同一帧内无论 schedule 多少次，只执行最后一次注册的任务，
 * 并把最新序号传给它；任何中间状态都不会触发调整，杜绝旧补偿重复累加。
 */
export class Scheduler {
  constructor(frame) {
    this.frame = frame || defaultFrame();
    this._cb = null;
    this._work = null;
    this._seq = 0;
    this.runs = 0;
    this.coalesced = 0;
  }

  schedule(work) {
    this._seq++;
    const seq = this._seq;
    if (this._cb) {
      // 已有一帧待执行：只替换任务，不再申请新帧
      this.coalesced++;
      this._work = work;
      return seq;
    }
    this._work = work;
    this._cb = () => {
      this._cb = null;
      this.runs++;
      const job = this._work;
      this._work = null;
      const merged = this.coalesced; // 本帧合并掉的调度次数
      this.coalesced = 0;
      job && job(this._seq, merged);
    };
    this._handle = this.frame.request(this._cb);
    return seq;
  }

  get pending() { return this._cb !== null; }
  get seq() { return this._seq; }

  cancel() {
    if (this._cb) this.frame.cancel(this._handle);
    this._cb = null;
    this._work = null;
  }
}

/**
 * 阅读锚点跟踪。内层滚动不会移动外层阅读内容，锚点天然保留；
 * 只有外层被迫位移时锚点才会漂移，此时优先保证光标可见，
 * 若回滚外层不会重新遮住光标才恢复锚点，否则如实记录漂移。
 */
export class AnchorTracker {
  capture(anchor) {
    this.anchor = anchor
      ? { id: anchor.id, outerScrollTop: anchor.outerScrollTop, viewportTop: r3(anchor.viewportTop) }
      : null;
    return this.anchor;
  }

  restorePlan(outerDelta, caretAfter, visible) {
    if (!this.anchor) return { restore: 0, drift: 0, blocked: false, anchor: null };
    if (outerDelta === 0) return { restore: 0, drift: 0, blocked: false, anchor: { ...this.anchor } };
    const candidate = -outerDelta; // 回滚外层以恢复锚点（加到 scrollTop 的增量）
    // 内容随 scrollTop 反向移动：光标的视口坐标位移为 -candidate
    const caretShift = -candidate;
    const blocked =
      caretAfter.bottom + caretShift > visible.bottom ||
      caretAfter.top + caretShift < visible.top;
    if (blocked) {
      // 回滚会重新遮住光标：光标优先，锚点漂移 outerDelta（内容上移为负漂移）
      return { restore: 0, drift: r3(-outerDelta), blocked: true, anchor: { ...this.anchor } };
    }
    return { restore: r3(candidate), drift: 0, blocked: false, anchor: { ...this.anchor } };
  }
}
