(function (global, factory) {
  if (typeof define === "function" && define.amd) {
    define(['exports'], factory);
  } else if (typeof exports !== "undefined") {
    factory(exports);
  } else {
    var mod = {
      exports: {}
    };
    factory(mod.exports);
    global.bodyScrollLock = mod.exports;
  }
})(this, function (exports) {
  'use strict';
  // Adopted and modified solution from Bohdan Didukh (2017)
  // https://stackoverflow.com/questions/41594997/ios-10-safari-prevent-scrolling-behind-a-fixed-overlay-and-maintain-scroll-posi
  var __spreadArray = (this && this.__spreadArray) || function (to, from, pack) {
      if (pack || arguments.length === 2) for (var i = 0, l = from.length, ar; i < l; i++) {
          if (ar || !(i in from)) {
              if (!ar) ar = Array.prototype.slice.call(from, 0, i);
              ar[i] = from[i];
          }
      }
      return to.concat(ar || Array.prototype.slice.call(from));
  };
  Object.defineProperty(exports, "__esModule", { value: true });
  exports._internals = exports.enableBodyScroll = exports.clearAllBodyScrollLocks = exports.disableBodyScroll = void 0;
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
  var hasPassiveEvents = false;
  if (typeof window !== 'undefined') {
      var passiveTestOptions = {
          get passive() {
              hasPassiveEvents = true;
              return undefined;
          },
      };
      window.addEventListener('testPassive', null, passiveTestOptions);
      window.removeEventListener('testPassive', null, passiveTestOptions);
  }
  var isIosDevice = typeof window !== 'undefined' &&
      window.navigator &&
      window.navigator.platform &&
      (/iP(ad|hone|od)/.test(window.navigator.platform) ||
          (window.navigator.platform === 'MacIntel' && window.navigator.maxTouchPoints > 1));
  /** @type {Array<{targetElement: any, options: BodyScrollOptions}>} */
  var locks = [];
  var documentListenerAdded = false;
  /** @type {Map<number, GestureState>} */
  var gestures = new Map();
  var previousBodyOverflowSetting;
  var previousBodyPosition;
  var previousBodyPaddingRight;
  var listenerOptions = hasPassiveEvents ? { capture: true, passive: false } : true;
  var getTouchIdentifier = function (touch) { return touch.identifier; };
  var findLiveTouch = function (touchList, identifier) {
      if (!touchList)
          return null;
      for (var i = 0; i < touchList.length; i += 1) {
          if (touchList[i].identifier === identifier)
              return touchList[i];
      }
      return null;
  };
  // Returns true when a lock's allowTouchMove explicitly opts the node out.
  var allowTouchMoveFor = function (el) {
      return locks.some(function (lock) {
          if (lock.options.allowTouchMove && lock.options.allowTouchMove(el)) {
              return true;
          }
          return false;
      });
  };
  var isElement = function (el) { return !!el && el.nodeType === 1; };
  var isWithinLock = function (el) {
      return locks.some(function (lock) {
          return lock.targetElement === el ||
              (typeof lock.targetElement.contains === 'function' && lock.targetElement.contains(el));
      });
  };
  // An element counts as scrollable only when it actually has overflowing
  // content and an overflow mode that lets the user scroll it. overflow:hidden
  // containers are deliberately excluded: their content can only be moved by
  // script, so they must never consume a touch gesture.
  var isScrollable = function (el) {
      if (!isElement(el))
          return false;
      var style = window.getComputedStyle(el);
      var overflowY = style && style.overflowY;
      var supportsTouchScroll = overflowY === 'auto' || overflowY === 'scroll' || overflowY === 'overlay';
      return supportsTouchScroll && el.scrollHeight - el.clientHeight > 1;
  };
  // Nearest ancestor (the node itself included) that can actually scroll.
  var findScrollableAncestor = function (node) {
      var el = node;
      while (isElement(el)) {
          if (isScrollable(el))
              return el;
          el = el.parentElement;
      }
      return null;
  };
  // Walks from the touched node up to the lock boundary. The inner scroll area
  // consumes the movement first; once it reaches an edge, ancestor scroll areas
  // inside the same locked subtree keep consuming. Only when none of them can
  // move in the current direction may the page behind the drawer scroll, which
  // is the case in which the caller prevents the default.
  var canScrollInDirection = function (startEl, direction) {
      var el = startEl;
      while (isElement(el) && isWithinLock(el)) {
          if (isScrollable(el)) {
              if (direction > 0 && el.scrollTop > 0)
                  return true;
              if (direction < 0 && el.scrollHeight - el.scrollTop > el.clientHeight + 1)
                  return true;
          }
          el = el.parentElement;
      }
      return false;
  };
  var setOverflowHidden = function (options) {
      // If previousBodyPaddingRight is already set, don't set it again.
      if (previousBodyPaddingRight === undefined) {
          var reserveScrollBarGap = !!options && options.reserveScrollBarGap === true;
          var scrollBarGap = window.innerWidth - document.documentElement.clientWidth;
          if (reserveScrollBarGap && scrollBarGap > 0) {
              var computedBodyPaddingRight = parseInt(window.getComputedStyle(document.body).getPropertyValue('padding-right'), 10);
              previousBodyPaddingRight = document.body.style.paddingRight;
              document.body.style.paddingRight = "".concat(computedBodyPaddingRight + scrollBarGap, "px");
          }
      }
      // If previousBodyOverflowSetting is already set, don't set it again.
      if (previousBodyOverflowSetting === undefined) {
          previousBodyOverflowSetting = document.body.style.overflow;
          document.body.style.overflow = 'hidden';
      }
  };
  var restoreOverflowSetting = function () {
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
  var setPositionFixed = function () {
      return window.requestAnimationFrame(function () {
          // If previousBodyPosition is already set, don't set it again.
          if (previousBodyPosition === undefined) {
              previousBodyPosition = {
                  position: document.body.style.position,
                  top: document.body.style.top,
                  left: document.body.style.left,
              };
              // Update the dom inside an animation frame
              var scrollY_1 = window.scrollY, scrollX = window.scrollX, innerHeight_1 = window.innerHeight;
              document.body.style.position = 'fixed';
              document.body.style.top = "".concat(-scrollY_1, "px");
              document.body.style.left = "".concat(-scrollX, "px");
              setTimeout(function () {
                  return window.requestAnimationFrame(function () {
                      // Attempt to check if the bottom bar appeared due to the position change
                      var bottomBarHeight = innerHeight_1 - window.innerHeight;
                      if (bottomBarHeight && scrollY_1 >= innerHeight_1) {
                          // Move the content further up so the bottom bar doesn't hide it
                          document.body.style.top = "-".concat(scrollY_1 + bottomBarHeight, "px");
                      }
                  });
              }, 300);
          }
      });
  };
  var restorePositionSetting = function () {
      if (previousBodyPosition !== undefined) {
          // Convert the position from "px" to Int
          var y = -parseInt(document.body.style.top, 10);
          var x = -parseInt(document.body.style.left, 10);
          // Restore styles
          document.body.style.position = previousBodyPosition.position;
          document.body.style.top = previousBodyPosition.top;
          document.body.style.left = previousBodyPosition.left;
          // Restore scroll
          window.scrollTo(x, y);
          previousBodyPosition = undefined;
      }
  };
  var handleTouchStart = function (event) {
      var touches = event.changedTouches || [];
      var simultaneous = touches.length > 1;
      for (var i = 0; i < touches.length; i += 1) {
          var touch = touches[i];
          var identifier = getTouchIdentifier(touch);
          // A second finger landing turns every in-flight finger into part of a
          // multi-touch gesture.
          var multi = simultaneous || gestures.size > 0;
          gestures.set(identifier, {
              identifier: identifier,
              target: touch.target,
              startY: touch.clientY,
              lastY: touch.clientY,
              direction: 0,
              allowTouchMove: allowTouchMoveFor(touch.target),
              multi: multi,
          });
          if (multi) {
              gestures.forEach(function (gesture) {
                  gesture.multi = true;
              });
          }
      }
  };
  var handleTouchMove = function (event) {
      var touch = event.changedTouches && event.changedTouches[0];
      if (!touch)
          return;
      var gesture = gestures.get(getTouchIdentifier(touch));
      // A move without a matching start (e.g. the lock was created mid-gesture)
      // is left to the browser.
      if (!gesture)
          return;
      // Multi-touch such as pinch-to-zoom is never blocked by the single-finger
      // lock. The live touch-list check also covers a second finger whose
      // touchstart landed before this lock existed.
      if (gesture.multi || (event.touches && event.touches.length > 1)) {
          gesture.multi = true;
          return;
      }
      // The explicit allowTouchMove exception only applies to gestures whose
      // starting node matched it.
      if (gesture.allowTouchMove)
          return;
      // Direction is decided per displacement, so reversing the finger restores
      // scrolling on the very next move.
      var deltaY = touch.clientY - gesture.lastY;
      gesture.lastY = touch.clientY;
      if (deltaY !== 0) {
          gesture.direction = deltaY > 0 ? 1 : -1;
      }
      if (gesture.direction === 0)
          return;
      if (!canScrollInDirection(gesture.target, gesture.direction)) {
          // Every scroll area inside the locked subtree is at its edge in this
          // direction: stop the page behind the drawer from following the finger.
          if (event.preventDefault)
              event.preventDefault();
      }
  };
  var handleTouchEnd = function (event) {
      var changedTouches = event.changedTouches || [];
      for (var i = 0; i < changedTouches.length; i += 1) {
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
          gestures.forEach(function (gesture) {
              var liveTouch = findLiveTouch(event.touches, gesture.identifier);
              gesture.multi = false;
              gesture.direction = 0;
              if (liveTouch) {
                  gesture.startY = liveTouch.clientY;
                  gesture.lastY = liveTouch.clientY;
              }
          });
      }
  };
  var attachDocumentListeners = function () {
      if (documentListenerAdded)
          return;
      // Capture phase: one set of document-level listeners serves every nested
      // lock, so drawers opening on top of each other never overwrite each other's
      // handlers the way per-element ontouchstart/ontouchmove assignments did.
      document.addEventListener('touchstart', handleTouchStart, listenerOptions);
      document.addEventListener('touchmove', handleTouchMove, listenerOptions);
      document.addEventListener('touchend', handleTouchEnd, listenerOptions);
      document.addEventListener('touchcancel', handleTouchEnd, listenerOptions);
      documentListenerAdded = true;
  };
  var detachDocumentListeners = function () {
      if (!documentListenerAdded)
          return;
      document.removeEventListener('touchstart', handleTouchStart, listenerOptions);
      document.removeEventListener('touchmove', handleTouchMove, listenerOptions);
      document.removeEventListener('touchend', handleTouchEnd, listenerOptions);
      document.removeEventListener('touchcancel', handleTouchEnd, listenerOptions);
      documentListenerAdded = false;
  };
  var disableBodyScroll = function (targetElement, options) {
      // targetElement must be provided
      if (!targetElement) {
          // eslint-disable-next-line no-console
          console.error('disableBodyScroll unsuccessful - targetElement must be provided when calling disableBodyScroll on IOS devices.');
          return;
      }
      // disableBodyScroll must not have been called on this targetElement before
      if (locks.some(function (lock) { return lock.targetElement === targetElement; })) {
          return;
      }
      var lock = {
          targetElement: targetElement,
          options: options || {},
      };
      locks = __spreadArray(__spreadArray([], locks, true), [lock], false);
      if (isIosDevice) {
          setPositionFixed();
      }
      else {
          setOverflowHidden(options);
      }
      // The touch guard is attached on every platform: desktop and Android browsers
      // dispatch touch events too, and the same nested-drawer boundaries apply.
      attachDocumentListeners();
  };
  exports.disableBodyScroll = disableBodyScroll;
  var clearAllBodyScrollLocks = function () {
      detachDocumentListeners();
      gestures.clear();
      if (isIosDevice) {
          restorePositionSetting();
      }
      else {
          restoreOverflowSetting();
      }
      locks = [];
  };
  exports.clearAllBodyScrollLocks = clearAllBodyScrollLocks;
  var enableBodyScroll = function (targetElement) {
      if (!targetElement) {
          // eslint-disable-next-line no-console
          console.error('enableBodyScroll unsuccessful - targetElement must be provided when calling enableBodyScroll on IOS devices.');
          return;
      }
      var nextLocks = locks.filter(function (lock) { return lock.targetElement !== targetElement; });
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
          }
          else {
              restoreOverflowSetting();
          }
      }
  };
  exports.enableBodyScroll = enableBodyScroll;
  // Internal hooks for event-sequence regression tests; not part of the
  // supported public API.
  exports._internals = {
      findScrollableAncestor: findScrollableAncestor,
      canScrollInDirection: canScrollInDirection,
      isScrollable: isScrollable,
      getGestures: function () { return gestures; },
      getLocks: function () { return locks; },
  };
  
});
