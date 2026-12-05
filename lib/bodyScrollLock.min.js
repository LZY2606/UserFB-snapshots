(function (global, factory) {
  if (typeof define === "function" && define.amd) {
    define(['exports'], factory);
  } else if (typeof exports !== "undefined") {
    factory(exports);
  } else {
    var mod = { exports: {} };
    factory(mod.exports);
    global.bodyScrollLock = mod.exports;
  }
})(this, function (exports) {
  'use strict';

"use strict";
// @flow
// Adopted and modified solution from Bohdan Didukh (2017)
// https://stackoverflow.com/questions/41594997/ios-10-safari-prevent-scrolling-behind-a-fixed-overlay-and-maintain-scroll-posi
Object.defineProperty(exports, "__esModule", { value: true });
exports.enableBodyScroll = exports.clearAllBodyScrollLocks = exports.disableBodyScroll = void 0;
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
const isIosDevice = typeof window !== 'undefined' &&
    window.navigator &&
    window.navigator.platform &&
    (/iP(ad|hone|od)/.test(window.navigator.platform) ||
        (window.navigator.platform === 'MacIntel' && window.navigator.maxTouchPoints > 1));
let locks = [];
let documentListenerAdded = false;
let previousBodyOverflowSetting;
let previousBodyPosition;
let previousBodyPaddingRight;
// A deferred position-fixed application may not have run yet when the matching
// lock is released. The generation counter cancels such a stale frame.
let positionGeneration = 0;
// One scroll gesture per touch identifier. Keeping state per identifier means a
// second finger can never borrow the first finger's origin, and a finger that is
// re-planted after a pinch starts from its own new position.
let touchStates = new Map();
// Touch identifiers whose gesture began on a node matched by an explicit
// allowTouchMove exception. The exception never applies to a gesture that
// started elsewhere, and never to a different node.
let allowTouchOrigin = new Map();
// The same native event reaches us through both a target handler and the
// document listener; process it once.
const handledEvents = typeof WeakSet === 'function' ? new WeakSet() : null;
const markHandled = (event) => {
    if (!event || typeof event !== 'object')
        return false;
    if (handledEvents) {
        if (handledEvents.has(event))
            return true;
        handledEvents.add(event);
        return false;
    }
    if (event.__bodyScrollLockHandled)
        return true;
    event.__bodyScrollLockHandled = true;
    return false;
};
// returns true when `el` matches an explicit allowTouchMove exception.
const allowTouchMove = (el) => locks.some(lock => {
    if (lock.options.allowTouchMove && lock.options.allowTouchMove(el)) {
        return true;
    }
    return false;
});
const preventDefault = (event) => {
    const e = event || (typeof window !== 'undefined' ? window.event : null);
    if (!e)
        return true;
    if (e.preventDefault)
        e.preventDefault();
    return false;
};
// The nearest element at or above the touch target that owns a lock. This is
// the drawer's lock boundary: whatever is inside may consume the gesture, but
// once everything up to this element is exhausted the page must not follow.
const findLockBoundary = (node) => {
    let el = node;
    const seen = [];
    while (el && el !== document && el !== document.documentElement && seen.indexOf(el) === -1) {
        if (locks.some(lock => lock.targetElement === el))
            return el;
        seen.push(el);
        el = el.parentNode || el.parentElement;
    }
    return null;
};
const getOverflow = (el) => {
    if (el && el.style && typeof el.style.overflow === 'string' && el.style.overflow) {
        return el.style.overflow;
    }
    if (typeof window !== 'undefined' && typeof window.getComputedStyle === 'function') {
        try {
            const style = window.getComputedStyle(el);
            if (style) {
                // `overflow-y` is the axis that matters for a vertical touch gesture.
                const vertical = style.overflowY || (style.getPropertyValue && style.getPropertyValue('overflow-y'));
                if (vertical && vertical !== 'visible')
                    return vertical;
                const value = style.overflow || (style.getPropertyValue && style.getPropertyValue('overflow'));
                if (value)
                    return value;
            }
        }
        catch (e) {
            // Non-browser test DOMs may not implement computed styles.
        }
    }
    return '';
};
const canElementScroll = (el) => {
    if (!el || typeof el !== 'object')
        return false;
    if (el === document.body || el === document.documentElement)
        return false;
    if (typeof el.scrollHeight !== 'number' || typeof el.clientHeight !== 'number')
        return false;
    if (el.scrollHeight - el.clientHeight <= 0)
        return false;
    const overflow = getOverflow(el);
    return overflow !== 'hidden' && overflow !== 'visible' && overflow !== 'clip';
};
// Finger moving down (positive delta) would reveal content above (scrollTop
// decreases); finger moving up requests content below. Direction is taken from
// every movement, so reversing the finger immediately reverses consumption.
const isAtTop = (el) => (typeof el.scrollTop === 'number' ? el.scrollTop : 0) <= 0;
const isAtBottom = (el) => typeof el.scrollTop === 'number' && el.scrollHeight - el.scrollTop <= el.clientHeight;
const canConsumeMovement = (el, delta) => delta > 0 ? !isAtTop(el) : !isAtBottom(el);
// Walk from the touch target towards the lock boundary and pick the nearest
// scroll box that can consume this movement. A box already at its edge is
// skipped, so the remaining movement continues with its scrollable ancestor.
const findConsumingAncestor = (node, boundary, delta) => {
    if (!boundary)
        return null;
    let el = node;
    const seen = [];
    while (el && seen.indexOf(el) === -1) {
        if (canElementScroll(el) && canConsumeMovement(el, delta))
            return el;
        if (el === boundary)
            break;
        seen.push(el);
        el = el.parentNode || el.parentElement;
    }
    return null;
};
const findTouchByIdentifier = (touches, identifier) => {
    if (!touches || !touches.length)
        return null;
    for (let i = 0; i < touches.length; i++) {
        if (touches[i].identifier === identifier)
            return touches[i];
    }
    return null;
};
// Real TouchEvents expose `touches`; some hosts and test harnesses only
// populate `targetTouches`.
const getTouches = (event) => event.touches || event.targetTouches || [];
const getChangedTouches = (event) => event.changedTouches || [];
const rememberTouch = (touch) => {
    if (!touch)
        return;
    touchStates.set(touch.identifier, { clientY: touch.clientY });
};
// The exception applies only when the node itself matches and the gesture
// began on that same node. `origin` records the identifier that started there.
const isAllowedTouch = (identifier, target) => {
    if (identifier === undefined || identifier === null || !target)
        return false;
    const origin = allowTouchOrigin.get(identifier);
    if (origin === undefined)
        return false;
    if (origin !== target)
        return false;
    return allowTouchMove(target);
};
const handleTouchStart = (event) => {
    if (markHandled(event))
        return;
    if (!locks.length)
        return;
    const touches = getTouches(event);
    if (touches.length > 1) {
        // A pinch is not a single-finger lock. Forget all previous origins and
        // anchor each finger where the pinch was observed.
        touchStates = new Map();
        allowTouchOrigin = new Map();
        for (let i = 0; i < touches.length; i++)
            rememberTouch(touches[i]);
        return;
    }
    const changed = getChangedTouches(event);
    const touch = (changed.length === 1 ? changed[0] : null) || touches[0];
    if (!touch)
        return;
    // Single-touch start: only this finger has an origin.
    touchStates = new Map();
    rememberTouch(touch);
    // Bind any explicit exception to this node and this touch only.
    allowTouchOrigin = new Map();
    const originTarget = event.target || (changed.length === 1 ? changed[0].target : null);
    if (allowTouchMove(originTarget)) {
        allowTouchOrigin.set(touch.identifier, originTarget);
    }
};
const handleTouchMove = (event) => {
    if (markHandled(event))
        return;
    if (!locks.length)
        return;
    const touches = getTouches(event);
    if (!touches.length)
        return;
    // A two-finger gesture is a pinch/zoom; leave it entirely to the browser.
    if (touches.length > 1) {
        touchStates = new Map();
        allowTouchOrigin = new Map();
        for (let i = 0; i < touches.length; i++)
            rememberTouch(touches[i]);
        return;
    }
    const changed = getChangedTouches(event);
    const identifier = changed.length ? changed[0].identifier : touches[0].identifier;
    const touch = findTouchByIdentifier(touches, identifier) || touches[0];
    const state = touchStates.get(touch.identifier);
    if (!state) {
        // Movement without a recorded origin (first move after a pinch that did not
        // report the remaining finger). Adopt this position; never consume using
        // another finger's old origin.
        rememberTouch(touch);
        return;
    }
    const delta = touch.clientY - state.clientY;
    state.clientY = touch.clientY;
    if (delta === 0)
        return;
    const target = event.target;
    if (isAllowedTouch(touch.identifier, target)) {
        // Explicit exception: this matched node keeps its own native scrolling.
        return;
    }
    const boundary = findLockBoundary(target);
    if (!boundary) {
        // The touch is on the page while a drawer is locked.
        preventDefault(event);
        return;
    }
    const consumer = findConsumingAncestor(target, boundary, delta);
    if (!consumer) {
        // Every scroll box up to the drawer's lock boundary is exhausted: stop the
        // page from following the finger.
        preventDefault(event);
    }
};
const handleTouchEnd = (event) => {
    if (markHandled(event))
        return;
    const changed = getChangedTouches(event);
    for (let i = 0; i < changed.length; i++) {
        touchStates.delete(changed[i].identifier);
        allowTouchOrigin.delete(changed[i].identifier);
    }
    const remaining = getTouches(event);
    if (!remaining.length) {
        touchStates = new Map();
        allowTouchOrigin = new Map();
        return;
    }
    // Any remaining finger is re-anchored at its current position. Its old
    // origin belonged to a different gesture phase (or to the lifted finger);
    // its allowTouchMove exception is dropped with it.
    touchStates = new Map();
    allowTouchOrigin = new Map();
    for (let i = 0; i < remaining.length; i++)
        rememberTouch(remaining[i]);
};
const setOverflowHidden = (options) => {
    // If previousBodyPaddingRight is already set, don't set it again.
    if (previousBodyPaddingRight === undefined) {
        const reserveScrollBarGap = !!options && options.reserveScrollBarGap === true;
        const scrollBarGap = window.innerWidth - document.documentElement.clientWidth;
        if (reserveScrollBarGap && scrollBarGap > 0) {
            const computedBodyPaddingRight = parseInt(window.getComputedStyle(document.body).getPropertyValue('padding-right'), 10);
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
const setPositionFixed = () => {
    const generation = positionGeneration;
    window.requestAnimationFrame(() => {
        // The last lock was released before this frame ran: do not apply stale state.
        if (generation !== positionGeneration)
            return;
        // If previousBodyPosition is already set, don't set it again.
        if (previousBodyPosition === undefined) {
            previousBodyPosition = {
                position: document.body.style.position,
                top: document.body.style.top,
                left: document.body.style.left,
                scrollX: window.scrollX,
                scrollY: window.scrollY,
            };
            // Update the dom inside an animation frame
            const { scrollY, scrollX, innerHeight } = window;
            document.body.style.position = 'fixed';
            document.body.style.top = `${-scrollY}px`;
            document.body.style.left = `${-scrollX}px`;
            setTimeout(() => window.requestAnimationFrame(() => {
                // Attempt to check if the bottom bar appeared due to the position change
                const bottomBarHeight = innerHeight - window.innerHeight;
                if (bottomBarHeight && scrollY >= innerHeight) {
                    // Move the content further up so that the bottom bar doesn't hide it
                    document.body.style.top = -(scrollY + bottomBarHeight);
                }
            }), 300);
        }
    });
};
const restorePositionSetting = () => {
    positionGeneration += 1;
    if (previousBodyPosition !== undefined) {
        // Convert the position from "px" to Int
        const y = -parseInt(document.body.style.top, 10);
        const x = -parseInt(document.body.style.left, 10);
        // Restore styles
        document.body.style.position = previousBodyPosition.position;
        document.body.style.top = previousBodyPosition.top;
        document.body.style.left = previousBodyPosition.left;
        // Restore scroll
        const scrollX = x || previousBodyPosition.scrollX || 0;
        const scrollY = y || previousBodyPosition.scrollY || 0;
        if (window.scrollTo)
            window.scrollTo(scrollX, scrollY);
        previousBodyPosition = undefined;
    }
};
const attachDocumentListeners = () => {
    if (documentListenerAdded)
        return;
    if (!document || typeof document.addEventListener !== 'function')
        return;
    document.addEventListener('touchstart', handleTouchStart, hasPassiveEvents ? { passive: true } : undefined);
    document.addEventListener('touchmove', handleTouchMove, hasPassiveEvents ? { passive: false } : undefined);
    document.addEventListener('touchend', handleTouchEnd, hasPassiveEvents ? { passive: true } : undefined);
    document.addEventListener('touchcancel', handleTouchEnd, hasPassiveEvents ? { passive: true } : undefined);
    documentListenerAdded = true;
};
const detachDocumentListeners = () => {
    if (!documentListenerAdded)
        return;
    if (!document || typeof document.removeEventListener !== 'function')
        return;
    document.removeEventListener('touchstart', handleTouchStart, hasPassiveEvents ? { passive: true } : undefined);
    document.removeEventListener('touchmove', handleTouchMove, hasPassiveEvents ? { passive: false } : undefined);
    document.removeEventListener('touchend', handleTouchEnd, hasPassiveEvents ? { passive: true } : undefined);
    document.removeEventListener('touchcancel', handleTouchEnd, hasPassiveEvents ? { passive: true } : undefined);
    documentListenerAdded = false;
};
const attachTargetHandlers = (targetElement) => {
    if (!targetElement || (typeof targetElement !== 'object' && typeof targetElement !== 'function'))
        return;
    try {
        targetElement.ontouchstart = handleTouchStart;
        targetElement.ontouchmove = handleTouchMove;
        targetElement.ontouchend = handleTouchEnd;
        targetElement.ontouchcancel = handleTouchEnd;
    }
    catch (e) {
        // Non-extensible host elements still get the document listeners.
    }
};
const detachTargetHandlers = (targetElement) => {
    if (!targetElement)
        return;
    try {
        targetElement.ontouchstart = null;
        targetElement.ontouchmove = null;
        targetElement.ontouchend = null;
        targetElement.ontouchcancel = null;
    }
    catch (e) {
        // Ignore non-extensible host elements.
    }
};
const lockStyles = (options) => {
    if (isIosDevice) {
        setPositionFixed();
    }
    else {
        setOverflowHidden(options);
    }
};
const disableBodyScroll = (targetElement, options) => {
    // targetElement must be provided
    if (!targetElement) {
        // eslint-disable-next-line no-console
        console.error('disableBodyScroll unsuccessful - targetElement must be provided when calling disableBodyScroll on IOS devices.');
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
    lockStyles(options);
    attachTargetHandlers(targetElement);
    attachDocumentListeners();
};
exports.disableBodyScroll = disableBodyScroll;
const clearAllBodyScrollLocks = () => {
    locks.forEach((lock) => {
        detachTargetHandlers(lock.targetElement);
    });
    detachDocumentListeners();
    touchStates = new Map();
    allowTouchOrigin = new Map();
    locks = [];
    if (isIosDevice) {
        restorePositionSetting();
    }
    else {
        restoreOverflowSetting();
    }
};
exports.clearAllBodyScrollLocks = clearAllBodyScrollLocks;
const enableBodyScroll = (targetElement) => {
    if (!targetElement) {
        // eslint-disable-next-line no-console
        console.error('enableBodyScroll unsuccessful - targetElement must be provided when calling enableBodyScroll on IOS devices.');
        return;
    }
    const remaining = locks.filter(lock => lock.targetElement !== targetElement);
    if (remaining.length === locks.length) {
        // Unlocking a target that is not locked (including a repeated unlock) is a
        // no-op and must never disturb the other active locks.
        return;
    }
    detachTargetHandlers(targetElement);
    locks = remaining;
    if (locks.length === 0) {
        detachDocumentListeners();
        touchStates = new Map();
        allowTouchOrigin = new Map();
    }
    // Page-level styles and scroll position are only restored with the last lock.
    if (locks.length === 0) {
        if (isIosDevice) {
            restorePositionSetting();
        }
        else {
            restoreOverflowSetting();
        }
    }
};
exports.enableBodyScroll = enableBodyScroll;

});
