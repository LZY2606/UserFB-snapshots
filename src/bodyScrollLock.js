// Adopted and modified solution from Bohdan Didukh (2017)
// https://stackoverflow.com/questions/41594997/ios-10-safari-prevent-scrolling-behind-a-fixed-overlay-and-maintain-scroll-posi

/**
 * @typedef {Object} BodyScrollOptions
 * @property {boolean} [reserveScrollBarGap]
 * @property {(el: EventTarget | null) => boolean} [allowTouchMove]
 */

/**
 * State of one finger, keyed by Touch.identifier. The legacy implementation
 * kept a single initialClientY, which could not tell two fingers apart and
 * reused a stale starting point after one of them lifted.
 *
 * @typedef {Object} GestureState
 * @property {number} identifier
 * @property {EventTarget} target                 node the finger landed on
 * @property {number} startY                      clientY at (re-)baseline
 * @property {number} lastY                       clientY of the previous move
 * @property {number} direction                   1 down, -1 up, 0 unknown
 * @property {boolean} allowTouchMove             allowTouchMove verdict for target
 * @property {boolean} multi                      part of a multi-touch gesture
 */

// Older browsers don't support event options, feature detect it.
let hasPassiveEvents = false;
if (typeof window !== 'undefined') {
  const passiveTestOptions = {
    get passive() {
      hasPassiveEvents = true;
      return undefined;
    },
  };
  window.addEventListener('testPassive', null, passiveTestOptions);
  window.removeEventListener('testPassive', null, passiveTestOptions);
}

const isIosDevice =
  typeof window !== 'undefined' &&
  window.navigator &&
  window.navigator.platform &&
  (/iP(ad|hone|od)/.test(window.navigator.platform) ||
    (window.navigator.platform === 'MacIntel' && window.navigator.maxTouchPoints > 1));

/** @type {Array<{targetElement: any, options: BodyScrollOptions}>} */
let locks = [];
let documentListenerAdded = false;
/** @type {Map<number, GestureState>} */
let gestures = new Map();
let previousBodyOverflowSetting;
let previousBodyPosition;
let previousBodyPaddingRight;

const listenerOptions = hasPassiveEvents ? { capture: true, passive: false } : true;

const getTouchIdentifier = touch => touch.identifier;

const findLiveTouch = (touchList, identifier) => {
  if (!touchList) return null;
  for (let i = 0; i < touchList.length; i += 1) {
    if (touchList[i].identifier === identifier) return touchList[i];
  }
  return null;
};

// Returns true when a lock's allowTouchMove explicitly opts the node out.
const allowTouchMoveFor = el =>
  locks.some(lock => {
    if (lock.options.allowTouchMove && lock.options.allowTouchMove(el)) {
      return true;
    }

    return false;
  });

const isElement = el => !!el && el.nodeType === 1;

const isWithinLock = el =>
  locks.some(
    lock =>
      lock.targetElement === el ||
      (typeof lock.targetElement.contains === 'function' && lock.targetElement.contains(el))
  );

// An element counts as scrollable only when it actually has overflowing
// content and an overflow mode that lets the user scroll it. overflow:hidden
// containers are deliberately excluded: their content can only be moved by
// script, so they must never consume a touch gesture.
const isScrollable = el => {
  if (!isElement(el)) return false;
  const style = window.getComputedStyle(el);
  const overflowY = style && style.overflowY;
  const supportsTouchScroll =
    overflowY === 'auto' || overflowY === 'scroll' || overflowY === 'overlay';
  return supportsTouchScroll && el.scrollHeight - el.clientHeight > 1;
};

// Nearest ancestor (the node itself included) that can actually scroll.
const findScrollableAncestor = node => {
  let el = node;
  while (isElement(el)) {
    if (isScrollable(el)) return el;
    el = el.parentElement;
  }
  return null;
};

// Walks from the touched node up to the lock boundary. The inner scroll area
// consumes the movement first; once it reaches an edge, ancestor scroll areas
// inside the same locked subtree keep consuming. Only when none of them can
// move in the current direction may the page behind the drawer scroll, which
// is the case in which the caller prevents the default.
const canScrollInDirection = (startEl, direction) => {
  let el = startEl;
  while (isElement(el) && isWithinLock(el)) {
    if (isScrollable(el)) {
      if (direction > 0 && el.scrollTop > 0) return true;
      if (direction < 0 && el.scrollHeight - el.scrollTop > el.clientHeight + 1) return true;
    }
    el = el.parentElement;
  }
  return false;
};

const setOverflowHidden = options => {
  // If previousBodyPaddingRight is already set, don't set it again.
  if (previousBodyPaddingRight === undefined) {
    const reserveScrollBarGap = !!options && options.reserveScrollBarGap === true;
    const scrollBarGap = window.innerWidth - document.documentElement.clientWidth;

    if (reserveScrollBarGap && scrollBarGap > 0) {
      const computedBodyPaddingRight = parseInt(
        window.getComputedStyle(document.body).getPropertyValue('padding-right'),
        10
      );
      previousBodyPaddingRight = document.body.style.paddingRight;
      document.body.style.paddingRight = `${computedBodyPaddingRight + scrollBarGap}px`;
    }
  }

  // If previousBodyOverflowSetting is already set, don't set it again.
  if (previousBodyOverflowSetting === undefined) {
    previousBodyOverflowSetting = document.body.style.overflow;
    document.body.style.overflow = 'hidden';
  }
};

const restoreOverflowSetting = () => {
  if (previousBodyPaddingRight !== undefined) {
    document.body.style.paddingRight = previousBodyPaddingRight;

    // Restore previousBodyPaddingRight to undefined so setOverflowHidden knows it
    // can be set again.
    previousBodyPaddingRight = undefined;
  }

  if (previousBodyOverflowSetting !== undefined) {
    document.body.style.overflow = previousBodyOverflowSetting;

    // Restore previousBodyOverflowSetting to undefined
    // so setOverflowHidden knows it can be set again.
    previousBodyOverflowSetting = undefined;
  }
};

const setPositionFixed = () =>
  window.requestAnimationFrame(() => {
    // If previousBodyPosition is already set, don't set it again.
    if (previousBodyPosition === undefined) {
      previousBodyPosition = {
        position: document.body.style.position,
        top: document.body.style.top,
        left: document.body.style.left,
      };

      // Update the dom inside an animation frame
      const { scrollY, scrollX, innerHeight } = window;
      document.body.style.position = 'fixed';
      document.body.style.top = `${-scrollY}px`;
      document.body.style.left = `${-scrollX}px`;

      setTimeout(
        () =>
          window.requestAnimationFrame(() => {
            // Attempt to check if the bottom bar appeared due to the position change
            const bottomBarHeight = innerHeight - window.innerHeight;
            if (bottomBarHeight && scrollY >= innerHeight) {
              // Move the content further up so the bottom bar doesn't hide it
              document.body.style.top = `-${scrollY + bottomBarHeight}px`;
            }
          }),
        300
      );
    }
  });

const restorePositionSetting = () => {
  if (previousBodyPosition !== undefined) {
    // Convert the position from "px" to Int
    const y = -parseInt(document.body.style.top, 10);
    const x = -parseInt(document.body.style.left, 10);

    // Restore styles
    document.body.style.position = previousBodyPosition.position;
    document.body.style.top = previousBodyPosition.top;
    document.body.style.left = previousBodyPosition.left;

    // Restore scroll
    window.scrollTo(x, y);

    previousBodyPosition = undefined;
  }
};

const handleTouchStart = event => {
  const touches = event.changedTouches || [];
  const simultaneous = touches.length > 1;

  for (let i = 0; i < touches.length; i += 1) {
    const touch = touches[i];
    const identifier = getTouchIdentifier(touch);
    // A second finger landing turns every in-flight finger into part of a
    // multi-touch gesture.
    const multi = simultaneous || gestures.size > 0;

    gestures.set(identifier, {
      identifier,
      target: touch.target,
      startY: touch.clientY,
      lastY: touch.clientY,
      direction: 0,
      allowTouchMove: allowTouchMoveFor(touch.target),
      multi,
    });

    if (multi) {
      gestures.forEach(gesture => {
        gesture.multi = true;
      });
    }
  }
};

const handleTouchMove = event => {
  const touch = event.changedTouches && event.changedTouches[0];
  if (!touch) return;

  const gesture = gestures.get(getTouchIdentifier(touch));
  // A move without a matching start (e.g. the lock was created mid-gesture)
  // is left to the browser.
  if (!gesture) return;

  // Multi-touch such as pinch-to-zoom is never blocked by the single-finger
  // lock. The live touch-list check also covers a second finger whose
  // touchstart landed before this lock existed.
  if (gesture.multi || (event.touches && event.touches.length > 1)) {
    gesture.multi = true;
    return;
  }

  // The explicit allowTouchMove exception only applies to gestures whose
  // starting node matched it.
  if (gesture.allowTouchMove) return;

  // Direction is decided per displacement, so reversing the finger restores
  // scrolling on the very next move.
  const deltaY = touch.clientY - gesture.lastY;
  gesture.lastY = touch.clientY;
  if (deltaY !== 0) {
    gesture.direction = deltaY > 0 ? 1 : -1;
  }
  if (gesture.direction === 0) return;

  if (!canScrollInDirection(gesture.target, gesture.direction)) {
    // Every scroll area inside the locked subtree is at its edge in this
    // direction: stop the page behind the drawer from following the finger.
    if (event.preventDefault) event.preventDefault();
  }
};

const handleTouchEnd = event => {
  const changedTouches = event.changedTouches || [];

  for (let i = 0; i < changedTouches.length; i += 1) {
    gestures.delete(getTouchIdentifier(changedTouches[i]));
  }

  if (!event.touches || event.touches.length === 0) {
    gestures.clear();
    return;
  }

  // The gesture collapsed back to a single finger. Every survivor must get a
  // fresh baseline at its live position - it cannot keep the lifted finger's
  // origin or its own stale starting point. This also covers a finger whose
  // touchstart was never observed by this lock.
  if (event.touches.length === 1) {
    gestures.forEach(gesture => {
      const liveTouch = findLiveTouch(event.touches, gesture.identifier);
      gesture.multi = false;
      gesture.direction = 0;
      if (liveTouch) {
        gesture.startY = liveTouch.clientY;
        gesture.lastY = liveTouch.clientY;
      }
    });
  }
};

const attachDocumentListeners = () => {
  if (documentListenerAdded) return;
  // Capture phase: one set of document-level listeners serves every nested
  // lock, so drawers opening on top of each other never overwrite each other's
  // handlers the way per-element ontouchstart/ontouchmove assignments did.
  document.addEventListener('touchstart', handleTouchStart, listenerOptions);
  document.addEventListener('touchmove', handleTouchMove, listenerOptions);
  document.addEventListener('touchend', handleTouchEnd, listenerOptions);
  document.addEventListener('touchcancel', handleTouchEnd, listenerOptions);
  documentListenerAdded = true;
};

const detachDocumentListeners = () => {
  if (!documentListenerAdded) return;
  document.removeEventListener('touchstart', handleTouchStart, listenerOptions);
  document.removeEventListener('touchmove', handleTouchMove, listenerOptions);
  document.removeEventListener('touchend', handleTouchEnd, listenerOptions);
  document.removeEventListener('touchcancel', handleTouchEnd, listenerOptions);
  documentListenerAdded = false;
};

export const disableBodyScroll = (targetElement, options) => {
  // targetElement must be provided
  if (!targetElement) {
    // eslint-disable-next-line no-console
    console.error(
      'disableBodyScroll unsuccessful - targetElement must be provided when calling disableBodyScroll on IOS devices.'
    );
    return;
  }

  // disableBodyScroll must not have been called on this targetElement before
  if (locks.some(lock => lock.targetElement === targetElement)) {
    return;
  }

  const lock = {
    targetElement,
    options: options || {},
  };

  locks = [...locks, lock];

  if (isIosDevice) {
    setPositionFixed();
  } else {
    setOverflowHidden(options);
  }

  // The touch guard is attached on every platform: desktop and Android browsers
  // dispatch touch events too, and the same nested-drawer boundaries apply.
  attachDocumentListeners();
};

export const clearAllBodyScrollLocks = () => {
  detachDocumentListeners();
  gestures.clear();

  if (isIosDevice) {
    restorePositionSetting();
  } else {
    restoreOverflowSetting();
  }

  locks = [];
};

export const enableBodyScroll = targetElement => {
  if (!targetElement) {
    // eslint-disable-next-line no-console
    console.error(
      'enableBodyScroll unsuccessful - targetElement must be provided when calling enableBodyScroll on IOS devices.'
    );
    return;
  }

  const nextLocks = locks.filter(lock => lock.targetElement !== targetElement);
  // Releasing an unknown or already-released target must not touch the
  // remaining locks or restore any body styles.
  if (nextLocks.length === locks.length) {
    return;
  }
  locks = nextLocks;

  // Body overflow, padding and scroll position are held until the very last
  // lock goes away.
  if (locks.length === 0) {
    detachDocumentListeners();
    gestures.clear();

    if (isIosDevice) {
      restorePositionSetting();
    } else {
      restoreOverflowSetting();
    }
  }
};

// Internal hooks for event-sequence regression tests; not part of the
// supported public API.
export const _internals = {
  findScrollableAncestor,
  canScrollInDirection,
  isScrollable,
  getGestures: () => gestures,
  getLocks: () => locks,
};
