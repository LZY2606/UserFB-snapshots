// viewport-core.mjs
// 视口锚定核心（无 DOM 依赖，同一份实现被三处使用）：
//   1. web/js/app.mjs        —— 真实浏览器环境（visualViewport + DOM 测量/滚动）
//   2. web/js/sim-scenarios.mjs + 面板 —— 显式模型重放（ScriptedEnv）
//   3. test/checks.mjs       —— normal / counterexample / recovery 三组真实断言
//
// 坐标约定（requirements.md）：所有观测先换算到「布局视口 CSS 逻辑像素」坐标系。
//   - getBoundingClientRect() / Range rect 即该坐标系下的客户区矩形；
//   - visualViewport.offsetTop/offsetLeft + width/height 给出可视视口在该
//     坐标系中的矩形；
//   - 安全显露矩形 = 可视视口 ∩ 安全区 inset ∩ 顶部工具栏/底部操作条之外。
//
// 滚动传播约定：chain 从「最内层仍可滚动容器」排到最外层；需要位移时先在
// 内层按当前方向的真实余量消费，余量不足再把剩余量传给外层。当前已可见时
// needed === 0，不产生任何写入。
//
// 合并约定：createOrchestrator 的 request() 在一个调度帧内只保留最新一次
// 请求；flush() 永远调用 env.measure() 读取「最新布局」，并以绝对 scrollTop
// 写入，因此连续 resize/scroll/focus 事件不会把旧补偿重复累加。

export const CORE_VERSION = '1.0.0';

export const clamp = (v, min, max) => Math.min(max, Math.max(min, v));

const cloneJSON = (v) => (v === undefined ? undefined : JSON.parse(JSON.stringify(v)));

/** 可视视口矩形（布局视口 CSS 像素坐标）。 */
export function visualRectOf(model) {
  const v = model?.visual ?? {};
  const left = v.offsetLeft ?? 0;
  const top = v.offsetTop ?? 0;
  return {
    left,
    top,
    right: left + (v.width ?? 0),
    bottom: top + (v.height ?? 0),
  };
}

/**
 * 按显式模型推导顶/底固定条矩形。
 * 规则（面板模拟采用，真实环境直接测量 DOM rect，不经过此函数）：
 *   顶部工具栏贴布局视口顶部，高度 = safe.top + toolbarH；
 *   底部操作条贴布局视口底部，高度 = actionBarH + safe.bottom。
 */
export function deriveBars(model) {
  const safe = model?.safe ?? {};
  const toolbarH = model?.toolbarH ?? 0;
  const actionBarH = model?.actionBarH ?? 0;
  const w = model?.layout?.width ?? 0;
  const h = model?.layout?.height ?? 0;
  const safeTop = safe.top ?? 0;
  const safeBottom = safe.bottom ?? 0;
  return {
    top: { left: 0, top: 0, right: w, bottom: safeTop + toolbarH },
    bottom: {
      left: 0,
      top: h - safeBottom - actionBarH,
      right: w,
      bottom: h - safeBottom,
    },
  };
}

/**
 * 计算焦点光标可停留的安全矩形。
 * @param {object} model 显式视口模型
 * @param {{top?:Rect,bottom?:Rect,left?:Rect,right?:Rect}} [bars] 固定条矩形
 * @param {{gap?:number}} [opts] 与固定条之间保留的间隙
 */
export function computeSafeRect(model, bars, opts = {}) {
  const gap = opts.gap ?? 0;
  const vr = visualRectOf(model);
  const safe = model?.safe ?? {};

  let top = vr.top + (safe.top ?? 0);
  let bottom = vr.bottom - (safe.bottom ?? 0);
  let left = vr.left + (safe.left ?? 0);
  let right = vr.right - (safe.right ?? 0);

  if (bars?.top) top = Math.max(top, bars.top.bottom + gap);
  if (bars?.bottom) bottom = Math.min(bottom, bars.bottom.top - gap);
  if (bars?.left) left = Math.max(left, bars.left.right + gap);
  if (bars?.right) right = Math.min(right, bars.right.left - gap);

  // 极端情况下安全区比光标还矮（超大键盘 + 横屏）：退化为可视区中线附近，
  // 保证规划器仍能给出一个方向明确的最小位移。
  if (top > bottom) {
    const mid = (vr.top + vr.bottom) / 2;
    top = mid - 1;
    bottom = mid + 1;
  }
  if (left > right) {
    const mid = (vr.left + vr.right) / 2;
    left = mid - 1;
    right = mid + 1;
  }
  return { top, bottom, left, right, width: right - left, height: bottom - top };
}

function rectOf(r) {
  return { top: r.top, bottom: r.bottom, left: r.left, right: r.right };
}

/**
 * 核心显露规划（纯函数）。
 *
 * @param {object} input
 * @param {Rect} input.caretRect 光标矩形（布局视口坐标）
 * @param {Rect} input.safeRect  安全显露矩形
 * @param {Array<{id:string,scrollTop:number,minScrollTop?:number,maxScrollTop:number}>} input.chain
 *        可滚动链，最内层在前
 * @returns {{needed:number,direction:number,innerDelta:number,outerDelta:number,
 *            steps:Array,unmet:number,revealed:boolean,caretBefore:Rect,caretAfter:Rect}}
 *   needed 带符号：>0 需要向下滚（scrollTop 增大，光标在视口中上移）。
 */
export function planReveal(input) {
  const caret = input.caretRect || input.caret;
  const safe = input.safeRect || input.safe;
  if (!caret || !safe) throw new Error('planReveal: caretRect and safeRect are required');

  const chain = (input.chain || []).map((n) => ({ minScrollTop: 0, ...n }));

  // 垂直方向的越界量（光标矩形可能同时超出上下，优先向下越界场景）。
  let needDown = 0;
  let needUp = 0;
  if (caret.bottom > safe.bottom) needDown = caret.bottom - safe.bottom;
  if (caret.top < safe.top) needUp = safe.top - caret.top;
  // 显式写出 0 分支，避免 -needUp 在无越界时产生 -0。
  const needed = needDown > 0 ? needDown : needUp > 0 ? -needUp : 0;
  const direction = needed > 0 ? 1 : needed < 0 ? -1 : 0;

  const steps = [];
  let remaining = Math.abs(needed);

  for (const node of chain) {
    if (remaining <= 1e-9) break;
    const cur = node.scrollTop ?? 0;
    const min = node.minScrollTop ?? 0;
    const max = node.maxScrollTop ?? cur;
    const capacity =
      direction > 0 ? Math.max(0, max - cur) : direction < 0 ? Math.max(0, cur - min) : 0;
    const consume = Math.min(remaining, capacity);
    if (consume <= 1e-9) {
      steps.push({ id: node.id, delta: 0, fromScrollTop: cur, toScrollTop: cur, capacity });
      continue;
    }
    const to = clamp(cur + direction * consume, min, max);
    const applied = to - cur;
    steps.push({ id: node.id, delta: applied, fromScrollTop: cur, toScrollTop: to, capacity });
    remaining -= Math.abs(applied);
  }

  // 链上每个容器滚动 d 都会让光标在布局视口坐标中反向移动 d（内层滚动
  // 移动光标自身，外层滚动移动整个内层容器）。
  const caretShift = steps.reduce((sum, s) => sum + s.delta, 0);
  const caretAfter = {
    top: caret.top - caretShift,
    bottom: caret.bottom - caretShift,
    left: caret.left ?? 0,
    right: caret.right ?? caret.left ?? 0,
  };

  return {
    needed,
    direction,
    innerDelta: steps[0]?.delta ?? 0,
    outerDelta: steps[1]?.delta ?? 0,
    steps,
    unmet: Math.max(0, remaining),
    revealed: remaining <= 1e-9,
    caretBefore: rectOf(caret),
    caretAfter,
  };
}

/**
 * 直接消费 materials/cases.json 中 normal 用例的扁平输入。
 * 输入只给了 inner_remaining（内层在所需方向上的剩余滚动余量），
 * 外层给一个足够大的余量以验证外溢 10px。
 */
export function planCaseInput(c) {
  const caretBottom = c.caret_bottom;
  const visibleBottom = c.visible_bottom;
  const innerRemaining = c.inner_remaining;
  const outerRemaining = c.outer_remaining ?? 1_000_000;
  return planReveal({
    caretRect: { top: caretBottom - 24, bottom: caretBottom, left: 16, right: 360 },
    safeRect: { top: Number.NEGATIVE_INFINITY, bottom: visibleBottom, left: Number.NEGATIVE_INFINITY, right: Number.POSITIVE_INFINITY },
    chain: [
      { id: 'inner', scrollTop: 0, minScrollTop: 0, maxScrollTop: innerRemaining },
      { id: 'outer', scrollTop: 0, minScrollTop: 0, maxScrollTop: outerRemaining },
    ],
  });
}

/**
 * 可合并的调整器。
 *
 * @param {object} deps
 * @param {{measure:Function, writeScroll:Function}} deps.env
 *        measure() 返回最新快照：{ source, model, bars, safeRect?, target,
 *        caretRect?, chain }；writeScroll(id, toScrollTop, step) 应用绝对位置。
 * @param {(flush:Function)=>void} [deps.scheduleFlush] 帧调度（浏览器用 rAF，
 *        测试可注入同步/手动队列）。
 * @param {()=>number} [deps.now]
 * @param {(trace:object)=>void} [deps.onTrace]
 */
export function createOrchestrator(deps = {}) {
  const env = deps.env;
  if (!env || typeof env.measure !== 'function' || typeof env.writeScroll !== 'function') {
    throw new Error('createOrchestrator: env.measure and env.writeScroll are required');
  }
  const scheduleFlush =
    deps.scheduleFlush ||
    ((fn) => {
      if (typeof requestAnimationFrame === 'function') requestAnimationFrame(fn);
      else queueMicrotask(fn);
    });
  const now = deps.now || (() => (typeof performance !== 'undefined' ? performance.now() : Date.now()));
  const onTrace = deps.onTrace || (() => {});

  let queued = false;
  let pendingReason = 'event';
  let pendingMeta = null;
  let flushCount = 0;
  const traces = [];

  function flush(reason = pendingReason, meta = pendingMeta) {
    queued = false;
    // 关键：每次刷新都重新测量，绝不复用事件发生时的旧几何/旧补偿。
    const snap = env.measure();
    const safeRect = snap.safeRect || computeSafeRect(snap.model, snap.bars, snap.safeOptions || {});
    const target = snap.target || null;
    const caretRect = target?.rect || snap.caretRect || null;
    const chain = snap.chain || [];

    const plan = caretRect ? planReveal({ caretRect, safeRect, chain }) : null;
    const writes = [];

    if (plan) {
      for (const step of plan.steps) {
        if (step.delta === 0) continue;
        const node = chain.find((n) => n.id === step.id);
        const to = clamp(step.toScrollTop, node?.minScrollTop ?? 0, node?.maxScrollTop ?? step.toScrollTop);
        const from = node ? node.scrollTop : undefined;
        env.writeScroll(step.id, to, step);
        writes.push({ id: step.id, fromScrollTop: from, toScrollTop: to, delta: to - (from ?? to) });
      }
    }

    // 写入后再测一次，得到可核对的真实/投影后坐标。
    const after = env.measure();
    const afterRect = after.target?.rect || after.caretRect || (plan ? plan.caretAfter : null);

    const trace = {
      seq: ++flushCount,
      t: now(),
      iso: new Date().toISOString(),
      source: snap.source || 'unknown',
      reason: reason || 'event',
      meta: meta ?? undefined,
      targetKind: target?.kind || (snap.caretRect ? 'caret' : null),
      targetId: target?.id || snap.targetId || null,
      model: cloneJSON(snap.model),
      bars: cloneJSON(snap.bars),
      safeRect: { ...safeRect },
      caretBefore: caretRect ? { ...caretRect } : null,
      plan: plan
        ? {
            needed: plan.needed,
            direction: plan.direction,
            innerDelta: plan.innerDelta,
            outerDelta: plan.outerDelta,
            unmet: plan.unmet,
            revealed: plan.revealed,
            steps: plan.steps.map((s) => ({ ...s })),
          }
        : null,
      writes,
      caretAfter: afterRect ? { ...afterRect } : null,
      adjusted: writes.length > 0,
      outcome: !plan
        ? 'no-target'
        : plan.unmet > 1e-9
          ? 'unmet-capacity'
          : writes.length > 0
            ? 'adjusted'
            : 'already-visible',
    };

    traces.push(trace);
    onTrace(trace);
    return trace;
  }

  /** 请求一次调整；同一调度帧内的多次调用合并为一次，参数以最新为准。 */
  function request(reason, meta) {
    pendingReason = reason || 'event';
    pendingMeta = meta ?? null;
    if (queued) return;
    queued = true;
    scheduleFlush(() => flush(pendingReason, pendingMeta));
  }

  return {
    request,
    flush: () => flush(),
    reset() {
      traces.length = 0;
      flushCount = 0;
    },
    get traces() {
      return traces;
    },
    get lastTrace() {
      return traces[traces.length - 1] || null;
    },
    get flushCount() {
      return flushCount;
    },
  };
}

/**
 * 脚本化虚拟环境：面板「视口模型」重放与 test/checks.mjs 共用。
 * 它实现与真实 RealEnv 相同的 measure/writeScroll 接口；坐标由显式模型
 * 与脚本快照给出，writeScroll 后按链上位移投影光标矩形，因此整条规划/
 * 合并/写入链路跑的是同一份真实核心代码。
 */
export function createScriptedEnv(initial = {}) {
  let state = {
    source: initial.source || 'sim:scripted',
    model: initial.model || {
      layout: { width: 390, height: 844 },
      visual: { offsetLeft: 0, offsetTop: 0, width: 390, height: 844, scale: 1 },
      safe: { top: 0, right: 0, bottom: 0, left: 0 },
      toolbarH: 56,
      actionBarH: 64,
      keyboardH: 0,
    },
    bars: initial.bars ?? null,
    safeRect: initial.safeRect ?? null,
    target: initial.target ?? (initial.caretRect ? { kind: 'caret', id: initial.targetId || 'caret', rect: initial.caretRect } : null),
    caretRect: initial.caretRect ?? null,
    chain: (initial.chain || []).map((n) => ({ ...n })),
  };

  const writeLog = [];

  function measure() {
    const bars = state.bars || deriveBars(state.model);
    const safeRect = state.safeRect || computeSafeRect(state.model, bars);
    return {
      source: state.source,
      model: cloneJSON(state.model),
      bars: cloneJSON(bars),
      safeRect: { ...safeRect },
      target: state.target ? { ...state.target, rect: { ...state.target.rect } } : null,
      caretRect: state.caretRect ? { ...state.caretRect } : null,
      chain: state.chain.map((n) => ({ ...n })),
    };
  }

  function writeScroll(id, toScrollTop) {
    const node = state.chain.find((n) => n.id === id);
    const from = node ? node.scrollTop : undefined;
    if (node) node.scrollTop = toScrollTop;
    const delta = toScrollTop - (from ?? toScrollTop);
    writeLog.push({ id, fromScrollTop: from, toScrollTop: toScrollTop, delta, n: writeLog.length + 1 });
    // 几何投影：该容器滚动 delta 后，目标矩形在布局坐标中反向移动 delta。
    if (delta !== 0) {
      if (state.target?.rect) {
        state.target.rect.top -= delta;
        state.target.rect.bottom -= delta;
      }
      if (state.caretRect) {
        state.caretRect.top -= delta;
        state.caretRect.bottom -= delta;
      }
    }
  }

  /** 用一份完整脚本快照替换当前世界（场景重放 / 合并演示切换最新布局）。 */
  function load(next) {
    if (!next) return;
    state = {
      source: next.source || state.source,
      model: next.model ? cloneJSON(next.model) : state.model,
      bars: next.bars ? cloneJSON(next.bars) : next.bars === null ? null : state.bars,
      safeRect: next.safeRect ? { ...next.safeRect } : next.safeRect === null ? null : state.safeRect,
      target: next.target ? { ...next.target, rect: { ...next.target.rect } } : next.target === null ? null : state.target,
      caretRect: next.caretRect ? { ...next.caretRect } : next.caretRect === null ? null : state.caretRect,
      chain: next.chain ? next.chain.map((n) => ({ ...n })) : state.chain,
    };
  }

  /** 滑块实时微调模型（嵌套合并 layout/visual/safe）。 */
  function patchModel(patch = {}) {
    state.model = {
      ...state.model,
      ...patch,
      layout: { ...state.model.layout, ...(patch.layout || {}) },
      visual: { ...state.model.visual, ...(patch.visual || {}) },
      safe: { ...state.model.safe, ...(patch.safe || {}) },
    };
    // 模型变化后交由 computeSafeRect 重新推导安全矩形。
    state.safeRect = null;
    state.bars = null;
  }

  return {
    measure,
    writeScroll,
    load,
    patchModel,
    get writeLog() {
      return writeLog;
    },
    get state() {
      return state;
    },
  };
}

/** 格式化坐标，供面板日志与文档复用（保留 1 位小数）。 */
export function fmtRect(r) {
  if (!r) return '—';
  const f = (n) => (typeof n === 'number' ? n.toFixed(1) : String(n));
  return `T${f(r.top)} B${f(r.bottom)} L${f(r.left)} R${f(r.right)}`;
}
