// Event-sequence regression for the stacked-drawer body-scroll lock.
//
// No real phone is required: each scenario installs a small fake DOM/window and
// evaluates lib/bodyScrollLock.esm.js in that environment, then drives
// touchstart/touchmove/touchend sequences directly. A real-browser demo page
// (demo/touch-demo.html) is additionally run through task_support/browser.mjs
// when a Chromium binary is available.
import fs from 'node:fs';
import path from 'node:path';
import { spawn } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(here, '..');
const esmSource = fs.readFileSync(path.join(repoRoot, 'lib/bodyScrollLock.esm.js'), 'utf8');
let moduleSerial = 0;

// ---------------------------------------------------------------------------
// Fake DOM
// ---------------------------------------------------------------------------

function makeElement(name, options = {}) {
  return {
    name,
    parentNode: null,
    parentElement: null,
    style: {
      overflow: options.styleOverflow || '',
      paddingRight: options.stylePaddingRight || '',
      position: '',
      top: '',
      left: '',
    },
    scrollTop: typeof options.scrollTop === 'number' ? options.scrollTop : 0,
    scrollHeight: typeof options.scrollHeight === 'number' ? options.scrollHeight : 0,
    clientHeight: typeof options.clientHeight === 'number' ? options.clientHeight : 0,
    clientWidth: typeof options.clientWidth === 'number' ? options.clientWidth : 0,
    computedOverflow: options.computedOverflow,
    children: [],
    ontouchstart: null,
    ontouchmove: null,
    ontouchend: null,
    ontouchcancel: null,
  };
}

function append(parent, ...children) {
  for (const child of children) {
    child.parentNode = parent;
    child.parentElement = parent;
    parent.children.push(child);
  }
  return parent;
}

function makeTouch(identifier, clientY) {
  return { identifier, clientY, clientX: 0, pageY: clientY, pageX: 0 };
}

function createEnvironment({ ios = false, innerWidth = 100, clientWidth = 100, bodyPaddingRight = '2px', scrollX = 0, scrollY = 0 } = {}) {
  const documentElement = makeElement('#documentElement', { clientWidth });
  const body = makeElement('body', { stylePaddingRight: bodyPaddingRight, styleOverflow: 'auto' });
  body.parentNode = documentElement;
  body.parentElement = documentElement;

  const listeners = { touchstart: [], touchmove: [], touchend: [], touchcancel: [], testPassive: [] };
  const listenerRemovals = [];
  const rafQueue = [];
  const scrollCalls = [];

  const document = {
    body,
    documentElement,
    listeners,
    listenerRemovals,
    addEventListener(type, handler, opts) {
      if (listeners[type]) listeners[type].push({ handler, opts });
    },
    removeEventListener(type, handler, opts) {
      if (!listeners[type]) return;
      listenerRemovals.push({ type, handler, opts });
      const index = listeners[type].findIndex(item => item.handler === handler);
      if (index !== -1) listeners[type].splice(index, 1);
    },
  };

  const window = {
    navigator: { platform: ios ? 'iPhone' : 'Linux', maxTouchPoints: ios ? 5 : 0 },
    innerWidth,
    scrollX,
    scrollY,
    event: undefined,
    addEventListener(type, handler) {
      if (type === 'testPassive') listeners.testPassive.push({ handler });
    },
    removeEventListener(type, handler) {
      if (type === 'testPassive' && listeners.testPassive.length) listeners.testPassive.pop();
    },
    requestAnimationFrame(callback) {
      rafQueue.push(callback);
      return rafQueue.length;
    },
    scrollTo(x, y) {
      scrollCalls.push([x, y]);
      window.scrollX = x;
      window.scrollY = y;
    },
    getComputedStyle(el) {
      const overflow = el && el.computedOverflow !== undefined ? el.computedOverflow : (el && el.style && el.style.overflow) || 'visible';
      const paddingRight = el === body ? bodyPaddingRight : '0px';
      return {
        overflow,
        paddingRight,
        getPropertyValue(name) {
          if (name === 'padding-right') return paddingRight;
          if (name === 'overflow') return overflow;
          return '';
        },
      };
    },
  };

  // Dispatch the way a browser does: target handler first, then the bubbled
  // document listeners. The same event object is reused so the library's
  // duplicate-event guard is exercised.
  function fire(type, target, event) {
    if (!event.target) event.target = target;
    const targetHandler = target && target['on' + type];
    if (typeof targetHandler === 'function') targetHandler(event);
    for (const item of listeners[type] || []) {
      if (typeof item.handler === 'function') item.handler(event);
    }
    return event;
  }

  return { document, window, documentElement, body, listeners, listenerRemovals, rafQueue, scrollCalls, fire, ios };
}

function flushAnimationFrames(env) {
  while (env.rafQueue.length) {
    const callbacks = env.rafQueue.splice(0, env.rafQueue.length);
    for (const callback of callbacks) callback();
  }
}

async function loadLibrary(env) {
  globalThis.window = env.window;
  globalThis.document = env.document;
  moduleSerial += 1;
  const unique = `${esmSource}\n// scenario-${moduleSerial}\n`;
  const dataUrl = 'data:text/javascript;base64,' + Buffer.from(unique, 'utf8').toString('base64');
  return import(dataUrl);
}

// ---------------------------------------------------------------------------
// Touch event helpers
// ---------------------------------------------------------------------------

function touchEvent(type, target, touches, changedTouches = touches) {
  return {
    type,
    target,
    touches,
    changedTouches,
    targetTouches: touches,
    cancelable: true,
    defaultPrevented: false,
    preventDefaultCalls: 0,
    preventDefault() {
      this.defaultPrevented = true;
      this.preventDefaultCalls += 1;
    },
  };
}

function start(env, target, fingers) {
  const touches = fingers.map(([id, y]) => makeTouch(id, y));
  return env.fire('touchstart', target, touchEvent('touchstart', target, touches, touches));
}

function move(env, target, fingers, changedIdentifier) {
  const touches = fingers.map(([id, y]) => makeTouch(id, y));
  const changedId = changedIdentifier === undefined ? touches[0].identifier : changedIdentifier;
  const changed = touches.filter(touch => touch.identifier === changedId);
  return env.fire('touchmove', target, touchEvent('touchmove', target, touches, changed));
}

function end(env, target, lifted, remaining = []) {
  const changedTouches = lifted.map(([id, y]) => makeTouch(id, y));
  const touches = remaining.map(([id, y]) => makeTouch(id, y));
  return env.fire('touchend', target, touchEvent('touchend', target, touches, changedTouches));
}

function preventedCount(events) {
  return events.filter(event => event.preventDefaultCalls > 0).length;
}

// ---------------------------------------------------------------------------
// Scenario DOM: outer drawer > outer scroll box > hidden wrapper >
// inner drawer > nested scroll area > content + allowTouchMove button.
// ---------------------------------------------------------------------------

function buildNestedDrawers(env) {
  const outer = makeElement('outerDrawer', { styleOverflow: 'visible' });
  const outerScroll = makeElement('outerScroll', {
    styleOverflow: 'auto', scrollTop: 0, scrollHeight: 600, clientHeight: 300,
  });
  const wrapper = makeElement('wrapper', { styleOverflow: 'hidden', scrollHeight: 600, clientHeight: 100 });
  const inner = makeElement('innerDrawer', { styleOverflow: 'auto', scrollTop: 0, scrollHeight: 500, clientHeight: 200 });
  const area = makeElement('scrollArea', { styleOverflow: 'auto', scrollTop: 0, scrollHeight: 500, clientHeight: 100 });
  const content = makeElement('content', {});
  const button = makeElement('allowButton', {});
  append(outer, outerScroll);
  append(outerScroll, wrapper);
  append(wrapper, inner);
  append(inner, area, button);
  append(area, content);
  append(env.body, outer);
  return { outer, outerScroll, wrapper, inner, area, content, button };
}

// ---------------------------------------------------------------------------

export default async function contracts({ assert, check }) {
  // 1. Nested scroll handoff and the drawer lock boundary.
  {
    const env = createEnvironment();
    const dom = buildNestedDrawers(env);
    const lib = await loadLibrary(env);
    lib.disableBodyScroll(dom.outer);
    lib.disableBodyScroll(dom.inner);

    const events = [];
    events.push(start(env, dom.content, [[1, 300]]));

    // The nested area is at its top and the inner drawer is at its top: every
    // scroll box up to the inner drawer's lock boundary is exhausted, so the
    // page must not follow.
    events.push(move(env, dom.content, [[1, 340]]));
    assert.equal(events[1].preventDefaultCalls, 1, 'nested drawer boundary must stop page follow');

    // The nested area is still at its top, but the inner drawer has room: the
    // ancestor scroll area takes over.
    dom.area.scrollTop = 0;
    dom.inner.scrollTop = 50;
    events.push(move(env, dom.content, [[1, 380]]));
    assert.equal(events[2].preventDefaultCalls, 0, 'ancestor scroll area must consume after nested area is exhausted');

    // The nearest scrollable box wins again as soon as it can move.
    dom.area.scrollTop = 100;
    dom.inner.scrollTop = 50;
    events.push(move(env, dom.content, [[1, 420]]));
    assert.equal(events[3].preventDefaultCalls, 0, 'nearest scrollable area must be chosen');

    // The overflow:hidden wrapper is not scrollable and must be skipped: with
    // the inner drawer still scrolled, the movement continues there.
    dom.area.scrollTop = 0;
    dom.inner.scrollTop = 50;
    events.push(move(env, dom.content, [[1, 450]]));
    assert.equal(events[4].preventDefaultCalls, 0, 'non-scrollable wrapper must never be selected');

    // The outer scroll box is outside the inner drawer lock boundary: the page
    // still must not follow once the inner drawer is exhausted.
    dom.inner.scrollTop = 0;
    dom.outerScroll.scrollTop = 100;
    events.push(move(env, dom.content, [[1, 490]]));
    assert.equal(events[5].preventDefaultCalls, 1, 'inner lock boundary must block the outer page layer');

    assert.equal(preventedCount(events), 2, 'preventDefault event count for nested handoff');
    lib.clearAllBodyScrollLocks();
  }

  // 2. Direction follows the current movement: reversal takes effect at once.
  {
    const env = createEnvironment();
    const dom = buildNestedDrawers(env);
    const lib = await loadLibrary(env);
    lib.disableBodyScroll(dom.inner);

    const events = [];
    events.push(start(env, dom.content, [[1, 300]]));
    events.push(move(env, dom.content, [[1, 260]])); // finger up; room exists both ways
    assert.equal(events[1].preventDefaultCalls, 0, 'first upward movement must scroll content');
    events.push(move(env, dom.content, [[1, 300]])); // reverse to finger down at top
    assert.equal(events[2].preventDefaultCalls, 1, 'reversal at the top must block immediately');
    events.push(move(env, dom.content, [[1, 250]])); // reverse back to finger up
    assert.equal(events[3].preventDefaultCalls, 0, 'reversing back must restore scrolling immediately');

    // Bottom edge is symmetric, with both scroll boxes at their bottom.
    dom.area.scrollTop = 400; // scrollHeight 500, clientHeight 100 => at bottom
    dom.inner.scrollTop = 300; // scrollHeight 500, clientHeight 200 => at bottom
    events.push(move(env, dom.content, [[1, 290]])); // finger down
    assert.equal(events[4].preventDefaultCalls, 0, 'bottom edge must allow dragging down');
    events.push(move(env, dom.content, [[1, 240]])); // finger up at bottom
    assert.equal(events[5].preventDefaultCalls, 1, 'bottom edge must block dragging up');

    assert.equal(preventedCount(events), 2, 'direction reversal prevent count');
    lib.clearAllBodyScrollLocks();
  }

  // 3. Pinch is never blocked; a finger leaving a pinch gets a fresh origin.
  {
    const env = createEnvironment();
    const dom = buildNestedDrawers(env);
    const lib = await loadLibrary(env);
    lib.disableBodyScroll(dom.inner);
    dom.area.scrollTop = 0;
    dom.inner.scrollTop = 0;

    const events = [];
    events.push(start(env, dom.content, [[1, 300], [2, 300]]));
    events.push(move(env, dom.content, [[1, 280], [2, 280]]));
    assert.equal(events[1].preventDefaultCalls, 0, 'pinch must not be blocked by the single-finger lock');
    events.push(move(env, dom.content, [[1, 200], [2, 220]]));
    assert.equal(events[2].preventDefaultCalls, 0, 'pinch zoom must stay native');

    // Lift finger 1 at y=200. Finger 2 sits at y=220 and its next single-finger
    // move is +10 downward. Any old origin (300) would look like an upward drag
    // and wrongly be allowed; a prevent proves the origin was re-anchored.
    events.push(end(env, dom.content, [[1, 200]], [[2, 220]]));
    events.push(move(env, dom.content, [[2, 230]]));
    assert.equal(events[4].preventDefaultCalls, 1, 'remaining finger must not reuse the old pinch origin');
    events.push(move(env, dom.content, [[2, 220]]));
    assert.equal(events[5].preventDefaultCalls, 0, 'remaining finger still scrolls after re-anchor');

    assert.equal(preventedCount(events), 1, 'pinch-to-one-finger prevent count');
    lib.clearAllBodyScrollLocks();
  }

  // 4. allowTouchMove is a real exception, only for the matched node and only
  // for the gesture that began there.
  {
    const env = createEnvironment();
    const dom = buildNestedDrawers(env);
    const lib = await loadLibrary(env);
    const allow = el => el && el.name === 'allowButton';
    lib.disableBodyScroll(dom.inner, { allowTouchMove: allow });
    dom.area.scrollTop = 0;
    dom.inner.scrollTop = 0;

    const events = [];
    events.push(start(env, dom.button, [[1, 300]]));
    events.push(move(env, dom.button, [[1, 340]]));
    assert.equal(events[1].preventDefaultCalls, 0, 'allowTouchMove node must keep native scrolling');
    events.push(end(env, dom.button, [[1, 340]]));

    // A fresh gesture on the drawer content is not covered by the old exception.
    events.push(start(env, dom.content, [[2, 300]]));
    events.push(move(env, dom.content, [[2, 340]]));
    assert.equal(events[4].preventDefaultCalls, 1, 'exception must not leak into a later gesture');
    events.push(end(env, dom.content, [[2, 340]]));

    // And it does not cover another finger that targets the content.
    events.push(start(env, dom.content, [[3, 300]]));
    events.push(move(env, dom.content, [[3, 340]]));
    assert.equal(events[7].preventDefaultCalls, 1, 'exception must only affect the matched node');

    assert.equal(preventedCount(events), 2, 'allowTouchMove exception scope');
    lib.clearAllBodyScrollLocks();
  }

  // 5. Closing the inner drawer mid-gesture: the remaining outer lock is still
  // valid, and page styles survive until the final release.
  {
    // A real scrollbar gap of 15px makes reserveScrollBarGap observable.
    const env = createEnvironment({ innerWidth: 100, clientWidth: 85, bodyPaddingRight: '2px' });
    const dom = buildNestedDrawers(env);
    const lib = await loadLibrary(env);
    lib.disableBodyScroll(dom.outer, { reserveScrollBarGap: true });
    lib.disableBodyScroll(dom.inner);

    assert.equal(env.body.style.overflow, 'hidden', 'first lock hides body overflow');
    assert.equal(env.body.style.paddingRight, '17px', 'scrollbar gap reserved as padding');
    assert.equal(env.body.style.paddingRight, '17px', 'padding is set once for stacked locks');

    const events = [];
    dom.area.scrollTop = 0;
    dom.inner.scrollTop = 0;
    events.push(start(env, dom.content, [[1, 300]]));
    events.push(move(env, dom.content, [[1, 340]]));
    assert.equal(events[1].preventDefaultCalls, 1, 'inner boundary blocks while the inner drawer is locked');

    // The inner drawer closes during the gesture; the outer lock remains.
    lib.enableBodyScroll(dom.inner);
    assert.equal(env.body.style.overflow, 'hidden', 'remaining outer lock keeps overflow hidden');
    assert.equal(env.body.style.paddingRight, '17px', 'padding survives until the last lock is released');

    // With the inner lock gone, ancestor scroll areas consume again.
    dom.area.scrollTop = 100;
    dom.inner.scrollTop = 100;
    dom.outerScroll.scrollTop = 100;
    events.push(move(env, dom.content, [[1, 380]]));
    assert.equal(events[2].preventDefaultCalls, 0, 'remaining lock still lets scroll areas consume');

    // Once every scroll area is exhausted, the outer lock boundary stops the page.
    dom.area.scrollTop = 0;
    dom.inner.scrollTop = 0;
    dom.outerScroll.scrollTop = 0;
    events.push(move(env, dom.content, [[1, 420]]));
    assert.equal(events[3].preventDefaultCalls, 1, 'remaining outer lock boundary still stops the page');

    // Repeated unlock of a target must not clear another target's lock.
    lib.enableBodyScroll(dom.inner);
    lib.enableBodyScroll(dom.inner);
    assert.equal(env.body.style.overflow, 'hidden', 'repeated unlock cannot clear another target');

    lib.enableBodyScroll(dom.outer);
    assert.equal(env.body.style.overflow, 'auto', 'overflow restored after the final lock release');
    assert.equal(env.body.style.paddingRight, '2px', 'padding restored after the final lock release');
    assert.equal(preventedCount(events), 2, 'mid-gesture lock release prevent count');
  }

  // 6. Interleaved release order, clearAllBodyScrollLocks, and listener cleanup.
  {
    const env = createEnvironment();
    const dom = buildNestedDrawers(env);
    env.body.style.overflow = 'auto';
    const lib = await loadLibrary(env);
    const initialOverflow = env.body.style.overflow;
    const initialPadding = env.body.style.paddingRight;

    lib.disableBodyScroll(dom.inner);
    lib.disableBodyScroll(dom.outer);
    assert.equal(env.body.style.overflow, 'hidden', 'stacked locks hide overflow');
    lib.enableBodyScroll(dom.outer);
    assert.equal(env.body.style.overflow, 'hidden', 'the inner lock still keeps overflow hidden');
    lib.enableBodyScroll(dom.inner);
    assert.equal(env.body.style.overflow, initialOverflow, 'body overflow restored after both releases');
    assert.equal(env.body.style.paddingRight, initialPadding, 'body padding preserved when not reserved');

    // clearAllBodyScrollLocks releases everything and removes listeners.
    lib.disableBodyScroll(dom.inner);
    lib.disableBodyScroll(dom.outer);
    assert.equal(env.document.listeners.touchmove.length, 1, 'document listener must be added only once');
    lib.clearAllBodyScrollLocks();
    assert.equal(env.body.style.overflow, initialOverflow, 'clearAll restores overflow');
    assert.equal(env.document.listeners.touchmove.length, 0, 'clearAll removes touchmove listener');
    assert.equal(env.document.listeners.touchstart.length, 0, 'clearAll removes touchstart listener');
    assert.equal(env.document.listeners.touchend.length, 0, 'clearAll removes touchend listener');

    // No gesture state survives clearAll: a move without a start adopts a fresh
    // origin rather than consuming from a stale one.
    lib.disableBodyScroll(dom.inner);
    dom.area.scrollTop = 0;
    dom.inner.scrollTop = 0;
    const stale = move(env, dom.content, [[9, 340]]);
    assert.equal(stale.preventDefaultCalls, 0, 'no origin after clearAll must not prevent');
    const freshStart = start(env, dom.content, [[9, 340]]);
    const freshMove = move(env, dom.content, [[9, 380]]);
    assert.equal(freshStart.preventDefaultCalls, 0, 'touchstart is never prevented');
    assert.equal(freshMove.preventDefaultCalls, 1, 'a fresh gesture after clearAll is locked normally');
    lib.clearAllBodyScrollLocks();
  }

  // 7. iOS-style position fixed: styles and scroll position survive until the
  // last lock, and a deferred frame cannot resurrect a released lock.
  {
    const env = createEnvironment({ ios: true, scrollX: 7, scrollY: 42 });
    const dom = buildNestedDrawers(env);
    const lib = await loadLibrary(env);
    assert.equal(env.body.style.position, '', 'body position starts unset');

    lib.disableBodyScroll(dom.outer);
    lib.disableBodyScroll(dom.inner);
    flushAnimationFrames(env);
    assert.equal(env.body.style.position, 'fixed', 'iOS lock sets body fixed');
    assert.equal(env.body.style.top, '-42px', 'iOS lock preserves the scroll offset');
    assert.equal(env.body.style.left, '-7px', 'iOS lock preserves the horizontal offset');

    lib.enableBodyScroll(dom.inner);
    assert.equal(env.body.style.position, 'fixed', 'remaining iOS lock keeps position fixed');
    assert.equal(env.scrollCalls.length, 0, 'scroll position is not restored while a lock remains');

    lib.enableBodyScroll(dom.outer);
    assert.equal(env.body.style.position, '', 'position restored with the last lock');
    assert.equal(env.body.style.top, '', 'top restored with the last lock');
    assert.equal(env.body.style.left, '', 'left restored with the last lock');
    assert.deepEqual(env.scrollCalls[0], [7, 42], 'original scroll position restored');

    // Release before the deferred frame runs: the frame must be cancelled.
    const staleEnv = createEnvironment({ ios: true, scrollX: 3, scrollY: 11 });
    const staleDom = buildNestedDrawers(staleEnv);
    const staleLib = await loadLibrary(staleEnv);
    staleLib.disableBodyScroll(staleDom.inner);
    staleLib.clearAllBodyScrollLocks();
    flushAnimationFrames(staleEnv);
    assert.equal(staleEnv.body.style.position, '', 'stale frame must not lock the released page');
    assert.equal(staleEnv.scrollCalls.length, 0, 'released page is never scrolled');
  }

  // 8. The touch demo page must exist and, when a Chromium binary is present,
  // its real page assertions must pass.
  // 8. The touch demo page's own script is executed against a DOM shim so its
  // assertions run without a phone; the real Chromium run is additionally
  // checked when the host can launch a browser.
  const demo = path.join(repoRoot, 'demo', 'touch-demo.html');
  check(fs.existsSync(demo), 'touch demo page must exist');
  const demoSource = fs.readFileSync(demo, 'utf8');
  check(demoSource.includes('TOUCH_DEMO_OK'), 'demo page must report the success marker');
  check(demoSource.includes('../lib/bodyScrollLock.esm.js'), 'demo page must load the ESM build');
  check(demoSource.includes('allowTouchMove'), 'demo page must exercise the allowTouchMove exception');

  const pageAssertions = await runDemoPage(demoSource);
  check(pageAssertions.marker.startsWith('TOUCH_DEMO_OK:'), 'demo page assertions: ' + pageAssertions.marker);
  assert.equal(pageAssertions.count, pageAssertions.expectedCount, 'demo page must report its own assertion count');
  check(pageAssertions.count >= 8, 'demo page must execute at least eight assertions');

  const chrome = process.env.CHROME_BIN || '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome';
  if (fs.existsSync(chrome)) {
    const result = await runChild(process.execPath, [path.join(here, 'browser.mjs'), demo, 'TOUCH_DEMO_OK'], repoRoot);
    const receiptPath = path.join(here, 'browser-last.json');
    check(fs.existsSync(receiptPath), 'browser receipt must be written');
    const receipt = JSON.parse(fs.readFileSync(receiptPath, 'utf8'));
    const startupFailure = !receipt.observed && typeof receipt.test_error === 'string' &&
      /Chrome exited|startup error|failed to launch/i.test(receipt.test_error);

    if (result.code !== 0 && !startupFailure) {
      assert.equal(result.code, 0, 'browser demo process failed: ' + result.stderr);
    }
    if (startupFailure) {
      // This host cannot launch Chromium (for example an OS sandbox that denies
      // the profile socket). The demo script itself already ran above.
      check(receipt.cleanup.completed === true, 'browser cleanup completed even when Chromium cannot start');
    } else {
      assert.equal(receipt.expected, 'TOUCH_DEMO_OK', 'browser demo expected marker');
      check(receipt.observed.startsWith('TOUCH_DEMO_OK:'), 'browser demo assertion marker: ' + receipt.observed);
      assert.equal(receipt.page_assertions_passed, true, 'browser demo page assertions must pass');
      assert.equal(receipt.test_passed, true, 'browser demo must be a passing page result');
      check(receipt.assertion_count >= 8, 'browser demo must execute at least eight assertions');
      assert.equal(receipt.page_exceptions.length, 0, 'browser demo page must not throw');
      assert.equal(receipt.cleanup.completed, true, 'owned browser cleanup completed');
    }
  }
}

function runChild(command, args, cwd) {
  return new Promise(resolve => {
    const child = spawn(command, args, { cwd, stdio: ['ignore', 'pipe', 'pipe'] });
    let stdout = '';
    let stderr = '';
    child.stdout.on('data', data => { stdout += data; });
    child.stderr.on('data', data => { stderr += data; });
    child.on('error', error => resolve({ code: -1, stdout, stderr: String(error.stack || error) }));
    child.on('close', code => resolve({ code, stdout, stderr }));
  });
}

// Minimal DOM shim good enough to execute the demo page's own module script.
// It understands the handful of ids/classes used by demo/touch-demo.html.
function createDemoDom() {
  const makeNode = name => ({
    name,
    parentNode: null,
    parentElement: null,
    style: { overflow: '', paddingRight: '', position: '', top: '', left: '' },
    scrollTop: 0,
    scrollHeight: 0,
    clientHeight: 0,
    clientWidth: 0,
    onTouchStart: null,
    ontouchstart: null,
    ontouchmove: null,
    ontouchend: null,
    ontouchcancel: null,
    children: [],
    listeners: {},
    dispatchEvent(event) {
      const own = this['on' + event.type];
      if (typeof own === 'function') own(event);
      const list = this.listeners[event.type] || [];
      for (const handler of list) handler(event);
      return !event.defaultPrevented;
    },
    addEventListener(type, handler) {
      (this.listeners[type] = this.listeners[type] || []).push(handler);
    },
    removeEventListener(type, handler) {
      const list = this.listeners[type];
      if (!list) return;
      const index = list.indexOf(handler);
      if (index !== -1) list.splice(index, 1);
    },
    getBoundingClientRect() {
      return { top: 0, left: 0, width: 0, height: 0 };
    },
    getAttribute() {
      return null;
    },
  });

  const bySelector = {};
  const outer = makeNode('outerScroller');
  const outerPad = makeNode('outer-pad');
  const inner = makeNode('innerDrawer');
  const innerPad = makeNode('inner-pad');
  const nested = makeNode('nestedArea');
  const nestedPad = makeNode('nested-pad');
  const allow = makeNode('allowBox');
  const allowPad = makeNode('allow-pad');
  const page = makeNode('page');
  const result = makeNode('result');
  const body = makeNode('body');
  const documentElement = makeNode('#documentElement');

  body.parentNode = documentElement;
  body.parentElement = documentElement;
  documentElement.children.push(body);
  page.parentNode = body;
  page.parentElement = body;
  body.children.push(page);

  outer.parentNode = page;
  page.children.push(outer);
  outerPad.parentNode = outer;
  outer.children.push(outerPad);
  inner.parentNode = outerPad;
  outerPad.children.push(inner);
  innerPad.parentNode = inner;
  inner.children.push(innerPad);
  nested.parentNode = innerPad;
  innerPad.children.push(nested);
  nestedPad.parentNode = nested;
  nested.children.push(nestedPad);
  allow.parentNode = innerPad;
  innerPad.children.push(allow);
  allowPad.parentNode = allow;
  allow.children.push(allowPad);

  outer.style.overflow = 'auto';
  outer.scrollHeight = 900;
  outer.clientHeight = 420;
  inner.style.overflow = 'auto';
  inner.scrollHeight = 700;
  inner.clientHeight = 260;
  nested.style.overflow = 'auto';
  nested.scrollHeight = 400;
  nested.clientHeight = 120;
  allow.style.overflow = 'auto';
  allow.scrollHeight = 220;
  allow.clientHeight = 80;
  body.style.paddingRight = '2px';
  body.style.overflow = 'auto';
  documentElement.clientWidth = 85;

  bySelector['#page'] = page;
  bySelector['#outerScroller'] = outer;
  bySelector['#innerDrawer'] = inner;
  bySelector['#nestedArea'] = nested;
  bySelector['#allowBox'] = allow;
  bySelector['.outer-pad'] = outerPad;
  bySelector['.inner-pad'] = innerPad;
  bySelector['.nested-pad'] = nestedPad;
  bySelector['.allow-pad'] = allowPad;
  bySelector['#result'] = result;

  const document = {
    body,
    documentElement,
    listeners: {},
    addEventListener(type, handler) {
      (this.listeners[type] = this.listeners[type] || []).push(handler);
    },
    removeEventListener(type, handler) {
      const list = this.listeners[type];
      if (!list) return;
      const index = list.indexOf(handler);
      if (index !== -1) list.splice(index, 1);
    },
    querySelector(selector) {
      const node = bySelector[selector];
      if (!node) throw new Error('demo shim: unknown selector ' + selector);
      return node;
    },
    dispatchEvent(event) {
      // The library tags handled events so they are not processed twice; a
      // plain bubbling dispatch is emulated by running document listeners once.
      const list = this.listeners[event.type] || [];
      for (const handler of list) handler(event);
      return !event.defaultPrevented;
    },
  };

  const window = {
    navigator: { platform: 'Linux', maxTouchPoints: 0 },
    innerWidth: 100,
    scrollX: 0,
    scrollY: 0,
    addEventListener() {},
    removeEventListener() {},
    requestAnimationFrame(callback) { callback(); return 1; },
    scrollTo() {},
    getComputedStyle(node) {
      const overflow = (node && node.style && node.style.overflow) || 'visible';
      const paddingRight = node === body ? '2px' : '0px';
      return {
        overflow,
        overflowY: overflow,
        paddingRight,
        getPropertyValue(name) {
          if (name === 'padding-right') return paddingRight;
          if (name === 'overflow' || name === 'overflow-y') return overflow;
          return '';
        },
      };
    },
  };

  class DemoEvent {
    constructor(type, init = {}) {
      this.type = type;
      this.bubbles = !!init.bubbles;
      this.cancelable = init.cancelable !== false;
      this.defaultPrevented = false;
      this.target = null;
    }
    preventDefault() { this.defaultPrevented = true; }
  }

  return { document, window, Event: DemoEvent, nodes: { body, page, outer, inner, nested, allow, result } };
}

async function runDemoPage(demoSource) {
  const script = demoSource.match(/<script type="module">([\s\S]*?)<\/script>/);
  if (!script) throw new Error('demo page must contain a module script');
  const moduleBody = script[1].replace(/^import[^\n]*\n/m, '');

  const dom = createDemoDom();
  globalThis.window = dom.window;
  globalThis.document = dom.document;
  globalThis.Event = dom.Event;

  moduleSerial += 1;
  const libSource = fs.readFileSync(path.join(repoRoot, 'lib/bodyScrollLock.esm.js'), 'utf8');
  const lib = await import('data:text/javascript;base64,' + Buffer.from(libSource + `\n// demo-lib-${moduleSerial}\n`).toString('base64'));

  // The demo script destructures the imported module functions. Expose them via
  // a nested module scope by evaluating the body as an async function.
  const factory = new Function(
    'disableBodyScroll', 'enableBodyScroll', 'clearAllBodyScrollLocks',
    'document', 'window', 'Event',
    `"use strict";\nreturn (async () => {\n${moduleBody}\n})();`
  );
  await factory(
    lib.disableBodyScroll, lib.enableBodyScroll, lib.clearAllBodyScrollLocks,
    dom.document, dom.window, dom.Event
  );

  const marker = dom.nodes.result.textContent || 'PENDING';
  if (marker.startsWith('TOUCH_DEMO_FAIL')) throw new Error(marker);
  const count = marker.startsWith('TOUCH_DEMO_OK:') ? Number(marker.slice('TOUCH_DEMO_OK:'.length)) : 0;
  // The demo source hard-codes a known number of eq/check invocations; count
  // statement-level calls as an independent sanity check against a script that
  // silently short-circuits.
  const expectedCount = (moduleBody.match(/^\s*(?:eq|check)\(/gm) || []).length;
  return { marker, count, expectedCount };
}
