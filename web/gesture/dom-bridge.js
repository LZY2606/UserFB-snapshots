// DOM 适配层：把浏览器原生 Pointer Events 归一化后喂给 GestureArbiter，
// 并把仲裁器的捕获适配器接到真实 Element 的指针捕获上。
// 该模块只在浏览器中使用；核心仲裁器本身不依赖 DOM（Node 检查直接驱动）。

const ZONE_SELECTOR = '[data-zone]';
const CARD_SELECTOR = '[data-card-id]';

function nearest(el, selector) {
  if (!el || typeof el.closest !== 'function') return null;
  return el.closest(selector);
}

/**
 * 在 document 上委托监听 Pointer Events（配合 setPointerCapture 后事件仍会冒泡）。
 * @param {import('./arbiter.js').GestureArbiter} arbiter
 * @param {object} [options]
 * @param {(ev: PointerEvent) => void} [options.onNative] 每个原生事件的旁路回调（模拟器联动用）
 * @returns {{ destroy: () => void }}
 */
export function attachPointerBridge(arbiter, options = {}) {
  // 真实捕获适配器：仅对真实 DOM 节点生效；合成/脚本事件没有 node 时自动跳过。
  arbiter.captureAdapter = {
    acquire(pointerId, target) {
      if (target && typeof target.setPointerCapture === 'function') {
        try {
          target.setPointerCapture(pointerId);
        } catch {
          /* 合成指针或已释放等情况：忽略，仲裁计数不受影响 */
        }
      }
    },
    release(pointerId, target) {
      if (target && typeof target.releasePointerCapture === 'function') {
        try {
          if (target.hasPointerCapture && target.hasPointerCapture(pointerId)) {
            target.releasePointerCapture(pointerId);
          } else if (!target.hasPointerCapture) {
            target.releasePointerCapture(pointerId);
          }
        } catch {
          /* 捕获可能已由浏览器在 pointerup/cancel 时隐式释放 */
        }
      }
    },
  };

  const normalize = (native) => {
    const zoneNode = nearest(native.target, ZONE_SELECTOR);
    const cardNode = nearest(native.target, CARD_SELECTOR);
    return {
      type: native.type,
      pointerId: native.pointerId,
      pointerType: native.pointerType,
      x: native.clientX,
      y: native.clientY,
      zone: zoneNode ? zoneNode.dataset.zone : null,
      cardId: cardNode ? cardNode.dataset.cardId : null,
      node: native.target,
      zoneNode,
      cardNode,
      ts: native.timeStamp,
    };
  };

  const onPointerDown = (native) => {
    // 鼠标只响应主键；触摸/笔不受此限。
    if (native.pointerType === 'mouse' && native.button !== 0) return;
    const zoneNode = nearest(native.target, ZONE_SELECTOR);
    if (!zoneNode) return; // 非手势区域（面板、按钮等）不介入
    if (native.cancelable) native.preventDefault();
    const norm = normalize(native);
    options.onNative?.(native, norm);
    const rec = arbiter.dispatch(norm);
    options.onAfterDispatch?.(native, norm, rec);
  };

  const onPointerMove = (native) => {
    const zoneNode = nearest(native.target, ZONE_SELECTOR);
    // 捕获期间事件目标可能是捕获元素（仍带 data-zone）；无区域则不拦截原生行为。
    if (!zoneNode) return;
    if (native.cancelable && native.pointerType !== 'mouse') native.preventDefault();
    const norm = normalize(native);
    options.onNative?.(native, norm);
    const rec = arbiter.dispatch(norm);
    options.onAfterDispatch?.(native, norm, rec);
  };

  const onPointerEnd = (native) => {
    const zoneNode = nearest(native.target, ZONE_SELECTOR);
    if (!zoneNode) return;
    const norm = normalize(native);
    options.onNative?.(native, norm);
    const rec = arbiter.dispatch(norm);
    options.onAfterDispatch?.(native, norm, rec);
  };

  const onBlur = () => {
    // 窗口失焦：结束当前竞争并释放捕获（规格要求）。
    arbiter.abort('window-blur');
  };

  document.addEventListener('pointerdown', onPointerDown, { passive: false });
  document.addEventListener('pointermove', onPointerMove, { passive: false });
  document.addEventListener('pointerup', onPointerEnd, { passive: false });
  document.addEventListener('pointercancel', onPointerEnd, { passive: false });
  window.addEventListener('blur', onBlur);

  return {
    destroy() {
      document.removeEventListener('pointerdown', onPointerDown);
      document.removeEventListener('pointermove', onPointerMove);
      document.removeEventListener('pointerup', onPointerEnd);
      document.removeEventListener('pointercancel', onPointerEnd);
      window.removeEventListener('blur', onBlur);
    },
  };
}

/**
 * 在真实 DOM 上派发一个合成 PointerEvent（“界面内重放”使用）。
 * 事件会经过上面的同一个原生监听管线，因此与真实输入走完全相同的代码路径。
 */
export function dispatchSyntheticPointer(step, targetEl) {
  if (!targetEl || typeof targetEl.dispatchEvent !== 'function') return false;
  const typeMap = {
    pointerdown: 'pointerdown',
    pointermove: 'pointermove',
    pointerup: 'pointerup',
    pointercancel: 'pointercancel',
  };
  const type = typeMap[step.type];
  if (!type) return false;
  const isEnd = step.type === 'pointerup' || step.type === 'pointercancel';
  const init = {
    bubbles: true,
    cancelable: true,
    composed: true,
    pointerId: step.pointerId,
    pointerType: step.pointerType || 'touch',
    clientX: step.x,
    clientY: step.y,
    screenX: step.x,
    screenY: step.y,
    isPrimary: step.pointerId === 1,
    button: isEnd ? 0 : 0,
    buttons: isEnd ? 0 : 1,
    width: 0,
    height: 0,
    pressure: isEnd ? 0 : 0.5,
  };
  let event;
  try {
    event = new PointerEvent(type, init);
  } catch {
    event = new Event(type, { bubbles: true, cancelable: true });
    Object.assign(event, init);
  }
  targetEl.dispatchEvent(event);
  return true;
}

/** 按脚本步骤的 targetSelector / zone 解析要派发的真实元素。 */
export function resolveStepTarget(step, root = document) {
  if (step.targetSelector) {
    const el = root.querySelector(step.targetSelector);
    if (el) return el;
  }
  if (step.cardId) {
    const el = root.querySelector(`[data-card-id="${CSS.escape(String(step.cardId))}"]`);
    if (el) return el;
  }
  if (step.zone) {
    return root.querySelector(`[data-zone="${step.zone}"]`);
  }
  return root.querySelector('[data-zone]');
}
