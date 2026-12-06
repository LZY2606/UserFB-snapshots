// Minimal DOM + TouchEvent environment for event-sequence regression tests.
// It implements exactly what bodyScrollLock touches: element trees, computed
// styles, scroll metrics, document-level capture listeners and Touch events
// with stable identifiers. No real browser is required.

// CSSStyleDeclaration stores strings; assigning null/undefined clears the
// declaration instead of storing the value, mirroring the browser CSSOM setter.
const createStyle = () =>
  new Proxy(
    {},
    {
      set(target, prop, value) {
        target[prop] = value == null ? '' : String(value);
        return true;
      },
    }
  );

export function createElement(tag = 'div') {
  const el = {
    nodeType: 1,
    tagName: tag.toUpperCase(),
    nodeName: tag.toUpperCase(),
    id: '',
    style: createStyle(),
    dataset: {},
    children: [],
    parentElement: null,
    scrollTop: 0,
    scrollLeft: 0,
    scrollHeight: 0,
    clientHeight: 0,
    clientWidth: 0,
    __computed: {
      overflowY: 'visible',
      overflowX: 'visible',
      paddingRight: '0px',
      position: 'static',
      top: 'auto',
      left: 'auto',
    },
    appendChild(child) {
      child.parentElement = el;
      el.children.push(child);
      return child;
    },
    contains(other) {
      let node = other;
      while (node) {
        if (node === el) return true;
        node = node.parentElement;
      }
      return false;
    },
  };
  return el;
}

export class Touch {
  constructor({ identifier = 0, target = null, clientX = 0, clientY = 0 } = {}) {
    this.identifier = identifier;
    this.target = target;
    this.clientX = clientX;
    this.clientY = clientY;
    this.pageX = clientX;
    this.pageY = clientY;
  }
}

export class TouchEvent {
  constructor(type, init = {}) {
    this.type = type;
    this.changedTouches = init.changedTouches || [];
    this.touches = init.touches || init.changedTouches || [];
    this.targetTouches = this.touches;
    this.target = init.target || this.changedTouches[0]?.target || null;
    this.cancelable = init.cancelable !== false;
    this.bubbles = init.bubbles !== false;
    this.defaultPrevented = false;
    this.preventedCount = 0;
    this.stoppedCount = 0;
  }

  preventDefault() {
    this.preventedCount += 1;
    this.defaultPrevented = true;
  }

  stopPropagation() {
    this.stoppedCount += 1;
  }
}

const camelCase = prop => prop.replace(/-([a-z])/g, (_, ch) => ch.toUpperCase());

export function createEnv(options = {}) {
  const {
    platform = 'Linux',
    maxTouchPoints = 0,
    innerWidth = 100,
    clientWidth = 85,
    bodyOverflow = 'scroll',
    bodyPadding = '0px',
    scrollY = 0,
    scrollX = 0,
  } = options;

  const listeners = new Map();
  const rafQueue = [];

  const documentMock = {
    nodeType: 9,
    body: createElement('body'),
    documentElement: createElement('html'),
    __listeners: listeners,
    __prevented: 0,
    __events: [],
    addEventListener(type, fn) {
      if (!listeners.has(type)) listeners.set(type, []);
      listeners.get(type).push({ fn });
    },
    removeEventListener(type, fn) {
      const list = listeners.get(type);
      if (!list) return;
      const index = list.findIndex(entry => entry.fn === fn);
      if (index >= 0) list.splice(index, 1);
    },
    dispatchEvent(event) {
      documentMock.__events.push(event);
      for (const entry of [...(listeners.get(event.type) || [])]) {
        entry.fn(event);
      }
      documentMock.__prevented += event.preventedCount;
      return !event.defaultPrevented;
    },
  };
  documentMock.documentElement.clientWidth = clientWidth;
  documentMock.body.style.overflow = bodyOverflow;
  documentMock.body.style.paddingRight = bodyPadding;
  documentMock.body.__computed.paddingRight = bodyPadding;

  const windowMock = {
    innerWidth,
    innerHeight: 600,
    scrollY,
    scrollX,
    navigator: { platform, maxTouchPoints },
    event: undefined,
    addEventListener(type, fn, opts) {
      // Run the passive-feature-detection getter.
      void opts?.passive;
    },
    removeEventListener() {},
    getComputedStyle(el) {
      const computed = el.__computed;
      return {
        ...computed,
        getPropertyValue(prop) {
          return computed[camelCase(prop)] ?? '';
        },
      };
    },
    requestAnimationFrame(cb) {
      rafQueue.push(cb);
      return rafQueue.length;
    },
    __flushAnimationFrames() {
      while (rafQueue.length) rafQueue.shift()();
    },
    scrollTo(x, y) {
      windowMock.__scrolled = { x, y };
    },
    __scrolled: null,
    setTimeout,
    clearTimeout,
  };

  return { document: documentMock, window: windowMock };
}

// Convenience builder for one touch event. `live` is the full touch list still
// on the screen (for touchend, it excludes the lifted fingers).
export function dispatchTouch(documentMock, type, changed, live = changed) {
  const event = new TouchEvent(type, { changedTouches: changed, touches: live });
  documentMock.dispatchEvent(event);
  return event;
}

export const touch = (identifier, target, clientY, clientX = 0) =>
  new Touch({ identifier, target, clientX, clientY });
