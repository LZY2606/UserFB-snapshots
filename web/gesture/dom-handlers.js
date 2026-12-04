// 三个识别器的真实效果处理器：把仲裁结果落实到 DOM。
// 该模块不直接访问全局 document，所有元素通过 refs 注入，
// 因此 Node 检查可以传入最小假 DOM 来调用同一份真实实现。

const clamp = (v, min, max) => Math.min(max, Math.max(min, v));

function classListOf(el) {
  if (!el) return null;
  if (el.classList) return el.classList;
  // 极简假 DOM 兜底
  const set = new Set((el.className || '').split(/\s+/).filter(Boolean));
  return {
    add(...names) {
      names.forEach((n) => set.add(n));
      el.className = [...set].join(' ');
    },
    remove(...names) {
      names.forEach((n) => set.delete(n));
      el.className = [...set].join(' ');
    },
    contains(n) {
      return set.has(n);
    },
  };
}

/**
 * @param {object} refs
 * @param {HTMLElement} refs.sidebar 可滚动侧栏容器
 * @param {(cardId:string)=>HTMLElement|null} refs.getCard 按 data-card-id 找卡片
 * @param {HTMLElement} refs.stage 被缩放/平移的画布舞台
 * @param {{scale:number}} refs.view 共享视图状态（drag 换算舞台坐标、pinch 写回 scale）
 * @param {(info:object)=>void} [refs.onViewChange] 视图变化回调（刷新缩放徽标等）
 */
export function createDomGestureHandlers(refs) {
  const active = { scroll: null, drag: null, pinch: null };

  function cardFromCtx(ctx) {
    const id = ctx.cardId;
    if (id && typeof refs.getCard === 'function') {
      const el = refs.getCard(id);
      if (el) return el;
    }
    return ctx.event?.cardNode || ctx.event?.node || null;
  }

  return {
    // ---- 侧栏竖向滚动（胜出者） ----
    'sidebar-scroll': {
      start(ctx) {
        active.scroll = { baseScrollTop: refs.sidebar.scrollTop || 0 };
        classListOf(refs.sidebar)?.add('gesture-scroll-active');
      },
      update(ctx) {
        if (!active.scroll) return;
        // 手指向下（dy>0）内容跟随向下：scrollTop 减小。
        refs.sidebar.scrollTop = Math.max(0, active.scroll.baseScrollTop - ctx.dy);
      },
      commit() {
        classListOf(refs.sidebar)?.remove('gesture-scroll-active');
        active.scroll = null;
      },
      cancel() {
        // 落败或被中断：回滚到手势开始前的滚动位置，清除预览态。
        if (active.scroll) {
          refs.sidebar.scrollTop = active.scroll.baseScrollTop;
          classListOf(refs.sidebar)?.remove('gesture-scroll-active');
          active.scroll = null;
        }
      },
    },

    // ---- 卡片拖动（可能是胜出者，也可能是落败者） ----
    'card-drag': {
      start(ctx) {
        const card = cardFromCtx(ctx);
        if (!card) return;
        const baseTransform = card.style?.transform && card.style.transform !== 'none'
          ? card.style.transform
          : '';
        active.drag = { card, baseTransform };
        classListOf(card)?.add('gesture-drag-active');
      },
      update(ctx) {
        const d = active.drag;
        if (!d || !d.card || !d.card.style) return;
        // 卡片位于被 scale 的舞台内时，屏幕位移换算回舞台逻辑坐标。
        const scale = refs.view?.scale || 1;
        const tx = ctx.dx / scale;
        const ty = ctx.dy / scale;
        d.card.style.transform = `translate3d(${round(tx)}px, ${round(ty)}px, 0)`;
        d.card.style.zIndex = '20';
      },
      commit() {
        const d = active.drag;
        if (d?.card) {
          classListOf(d.card)?.remove('gesture-drag-active');
          d.card.style.zIndex = '';
          d.card.dataset.dragged = '1';
        }
        active.drag = null;
      },
      cancel() {
        // 关键：落败/取消时必须撤掉已发布的拖动预览，恢复原变换。
        const d = active.drag;
        if (d?.card) {
          if (d.card.style) d.card.style.transform = d.baseTransform || '';
          d.card.style.zIndex = '';
          classListOf(d.card)?.remove('gesture-drag-active');
          delete d.card.dataset?.dragged;
        }
        active.drag = null;
      },
    },

    // ---- 双指缩放画布 ----
    'pinch-zoom': {
      start(ctx) {
        active.pinch = { baseScale: refs.view?.scale || 1 };
        classListOf(refs.stage)?.add('gesture-pinch-active');
      },
      update(ctx) {
        const p = ctx.pinch;
        if (!active.pinch || !p) return;
        const scale = clamp(active.pinch.baseScale * p.ratio, 0.4, 2.6);
        if (refs.view) refs.view.scale = scale;
        if (refs.stage?.style) {
          refs.stage.style.transform = `scale(${round(scale)})`;
        }
        refs.onViewChange?.({ scale });
      },
      commit() {
        classListOf(refs.stage)?.remove('gesture-pinch-active');
        active.pinch = null;
        refs.onViewChange?.({ scale: refs.view?.scale || 1, committed: true });
      },
      cancel() {
        const p = active.pinch;
        if (p) {
          if (refs.view) refs.view.scale = p.baseScale;
          if (refs.stage?.style) refs.stage.style.transform = `scale(${round(p.baseScale)})`;
          classListOf(refs.stage)?.remove('gesture-pinch-active');
          active.pinch = null;
          refs.onViewChange?.({ scale: p.baseScale, rolledBack: true });
        }
      },
    },
  };
}

function round(n) {
  return Math.round(n * 100) / 100;
}

/** 重置整个原型视图到初始状态（重放台“重置视图”使用）。 */
export function resetPrototypeView(refs) {
  if (refs.sidebar) refs.sidebar.scrollTop = 0;
  if (refs.stage?.style) refs.stage.style.transform = 'scale(1)';
  if (refs.view) refs.view.scale = 1;
  if (refs.getCard) {
    // 卡片集合由调用方通过 refs.cards 提供时批量复位。
    for (const card of refs.cards || []) {
      if (card.style) card.style.transform = '';
      card.style.zIndex = '';
      classListOf(card)?.remove('gesture-drag-active');
      if (card.dataset) delete card.dataset.dragged;
    }
  }
  refs.onViewChange?.({ scale: 1, reset: true });
}
