// Event-sequence regression contracts for body-scroll-lock.
// Run: node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs
//
// Everything below drives synthetic Touch events through the real module in a
// lightweight DOM (task_support/dom-mock.mjs), so no phone or browser is needed
// for the gesture logic. One real-Chrome suite is spawned at the end for the
// interactive demo page (demo/index.html).
import { spawnSync } from 'node:child_process';
import { existsSync } from 'node:fs';
import { pathToFileURL } from 'node:url';
import path from 'node:path';
import { createEnv, createElement, dispatchTouch, touch } from './dom-mock.mjs';

const root = path.resolve(path.dirname(new URL(import.meta.url).pathname), '..');
const srcUrl = pathToFileURL(path.join(root, 'src/bodyScrollLock.js')).href;

let envCounter = 0;
const loadBsl = async env => {
  globalThis.window = env.window;
  globalThis.document = env.document;
  // A fresh query string bypasses the module cache so isIosDevice and the
  // passive-event probe are re-evaluated against this environment.
  return import(`${srcUrl}?env=${envCounter++}`);
};

const listenerCount = (env, type) => env.document.__listeners.get(type)?.length ?? 0;

// Builds the two-layer drawer: outerDrawer > innerDrawer > innerScroll > content.
const buildDrawers = () => {
  const body = createElement('body');
  const outerDrawer = createElement('div');
  outerDrawer.id = 'outerDrawer';
  Object.assign(outerDrawer, { scrollHeight: 600, clientHeight: 400, scrollTop: 50 });
  outerDrawer.__computed.overflowY = 'auto';

  const innerDrawer = createElement('div');
  innerDrawer.id = 'innerDrawer';
  Object.assign(innerDrawer, { scrollHeight: 300, clientHeight: 300, scrollTop: 0 });
  innerDrawer.__computed.overflowY = 'hidden';

  const innerScroll = createElement('div');
  innerScroll.id = 'innerScroll';
  Object.assign(innerScroll, { scrollHeight: 500, clientHeight: 200, scrollTop: 0 });
  innerScroll.__computed.overflowY = 'auto';

  const content = createElement('p');
  content.id = 'content';
  const plain = createElement('span');
  plain.id = 'plain';

  innerScroll.appendChild(content);
  innerScroll.appendChild(plain);
  innerDrawer.appendChild(innerScroll);
  outerDrawer.appendChild(innerDrawer);
  body.appendChild(outerDrawer);
  return { body, outerDrawer, innerDrawer, innerScroll, content, plain };
};

export default async ({ assert, check }) => {
  // ---------------------------------------------------------------------------
  // 1. Locking attaches one shared set of capture-phase document listeners
  // ---------------------------------------------------------------------------
  {
    const env = createEnv();
    const bsl = await loadBsl(env);
    const { outerDrawer, innerDrawer } = buildDrawers();

    bsl.disableBodyScroll(outerDrawer);
    for (const type of ['touchstart', 'touchmove', 'touchend', 'touchcancel']) {
      assert.equal(listenerCount(env, type), 1, `one ${type} listener after first lock`);
    }
    bsl.disableBodyScroll(innerDrawer);
    assert.equal(listenerCount(env, 'touchmove'), 1, 'nested lock must not add a second touchmove listener');
    assert.equal(bsl._internals.getLocks().length, 2, 'two locks registered');

    bsl.enableBodyScroll(innerDrawer);
    bsl.enableBodyScroll(outerDrawer);
    for (const type of ['touchstart', 'touchmove', 'touchend', 'touchcancel']) {
      assert.equal(listenerCount(env, type), 0, `${type} listener removed with the last lock`);
    }
  }

  // ---------------------------------------------------------------------------
  // 2. Inner scroll consumes first; ancestors take over at edges; page lock at
  //    the drawer boundary; direction reversal restores scrolling immediately
  // ---------------------------------------------------------------------------
  {
    const env = createEnv();
    const bsl = await loadBsl(env);
    const tree = buildDrawers();
    const { outerDrawer, innerDrawer, innerScroll, content } = tree;
    bsl.disableBodyScroll(outerDrawer);
    bsl.disableBodyScroll(innerDrawer);

    dispatchTouch(env.document, 'touchstart', [touch(1, content, 300)]);
    const gesture = () => bsl._internals.getGestures().get(1);
    assert.equal(gesture().startY, 300, 'gesture tracked by touch identifier with its own origin');
    assert.equal(gesture().multi, false, 'single finger is not a multi-touch gesture');

    // Finger moves up: inner area has room, it must consume the scroll itself.
    let e = dispatchTouch(env.document, 'touchmove', [touch(1, content, 280)]);
    assert.equal(e.preventedCount, 0, 'inner scroll area consumes the first upward drag');
    assert.equal(gesture().direction, -1, 'direction derived from this displacement');

    // Inner area pinned at its bottom; the outer drawer can still scroll.
    innerScroll.scrollTop = innerScroll.scrollHeight - innerScroll.clientHeight; // 300
    e = dispatchTouch(env.document, 'touchmove', [touch(1, content, 260)]);
    assert.equal(e.preventedCount, 0, 'ancestor scroll area keeps consuming past the inner edge');
    assert.equal(gesture().lastY, 260, 'lastY follows every move');

    // Both scroll areas at their bottom: dragging further up must lock the page.
    outerDrawer.scrollTop = outerDrawer.scrollHeight - outerDrawer.clientHeight; // 200
    e = dispatchTouch(env.document, 'touchmove', [touch(1, content, 240)]);
    assert.equal(e.preventedCount, 1, 'preventDefault at combined bottom boundary');
    assert.equal(env.document.__prevented, 1, 'document-level preventDefault counter = 1');

    // Reverse direction on the next move: scrolling is available again at once.
    e = dispatchTouch(env.document, 'touchmove', [touch(1, content, 260)]);
    assert.equal(e.preventedCount, 0, 'reversing the finger restores inner scrolling immediately');
    assert.equal(gesture().direction, 1, 'direction flips with the displacement');

    // Pin both areas at the top and pull down: the page must not follow.
    innerScroll.scrollTop = 0;
    outerDrawer.scrollTop = 0;
    e = dispatchTouch(env.document, 'touchmove', [touch(1, content, 280)]);
    assert.equal(e.preventedCount, 1, 'preventDefault at combined top boundary');
    assert.equal(env.document.__prevented, 2, 'document-level preventDefault counter = 2');

    dispatchTouch(env.document, 'touchend', [touch(1, content, 280)], []);
    assert.equal(bsl._internals.getGestures().size, 0, 'gesture state dropped on touchend');
    bsl.clearAllBodyScrollLocks();
  }

  // ---------------------------------------------------------------------------
  // 3. Pinch (two fingers) is never blocked by the single-finger lock, and when
  //    one finger lifts the survivor gets a fresh baseline instead of a stale one
  // ---------------------------------------------------------------------------
  {
    const env = createEnv();
    const bsl = await loadBsl(env);
    const { outerDrawer, innerDrawer, innerScroll, content } = buildDrawers();
    bsl.disableBodyScroll(outerDrawer);
    bsl.disableBodyScroll(innerDrawer);

    dispatchTouch(env.document, 'touchstart', [touch(1, content, 300)]);
    // Second finger lands: both fingers become part of a multi-touch gesture.
    dispatchTouch(env.document, 'touchstart', [touch(2, content, 200)]);
    assert.equal(bsl._internals.getGestures().get(1).multi, true, 'first finger promoted to multi-touch');
    assert.equal(bsl._internals.getGestures().get(2).multi, true, 'second finger tracked under its own id');

    // Pinch moves at a hard boundary (everything scrolled to the top) still pass.
    innerScroll.scrollTop = 0;
    outerDrawer.scrollTop = 0;
    let e = dispatchTouch(
      env.document,
      'touchmove',
      [touch(1, content, 310), touch(2, content, 190)],
      [touch(1, content, 310), touch(2, content, 190)]
    );
    assert.equal(e.preventedCount, 0, 'multi-touch gesture is never preventDefaulted by the lock');

    // Finger 2 lifts; finger 1 survives at y=310 and must be re-baselined there.
    dispatchTouch(env.document, 'touchend', [touch(2, content, 190)], [touch(1, content, 310)]);
    const survivor = bsl._internals.getGestures().get(1);
    check(survivor, 'surviving finger is still tracked');
    assert.equal(survivor.multi, false, 'survivor returns to single-finger mode');
    assert.equal(survivor.startY, 310, 'stale origin of the lifted finger is not reused');
    assert.equal(survivor.lastY, 310, 'baseline is the live position, not the original 300');
    assert.equal(survivor.direction, 0, 'direction is reset after the gesture collapses');

    // The very next displacement is judged from the new baseline.
    e = dispatchTouch(env.document, 'touchmove', [touch(1, content, 305)]);
    assert.equal(e.preventedCount, 0, 'post-pinch drag is evaluated from the fresh baseline');
    assert.equal(survivor.direction, -1, 'new direction detected after re-baseline');

    dispatchTouch(env.document, 'touchend', [touch(1, content, 305)], []);
    bsl.clearAllBodyScrollLocks();
  }

  // ---------------------------------------------------------------------------
  // 3b. Touches outside every locked subtree are always blocked, and two
  //     fingers landing in one touchstart are both marked multi-touch at once
  // ---------------------------------------------------------------------------
  {
    const env = createEnv();
    const bsl = await loadBsl(env);
    const { outerDrawer, innerDrawer, content } = buildDrawers();
    const outside = createElement('div');
    bsl.disableBodyScroll(outerDrawer);
    bsl.disableBodyScroll(innerDrawer);

    dispatchTouch(env.document, 'touchstart', [touch(1, outside, 300)]);
    let e = dispatchTouch(env.document, 'touchmove', [touch(1, outside, 320)]);
    assert.equal(e.preventedCount, 1, 'a drag starting outside any lock cannot scroll the page');
    dispatchTouch(env.document, 'touchend', [touch(1, outside, 320)], []);

    // Two new fingers arrive simultaneously in a single touchstart event.
    dispatchTouch(
      env.document,
      'touchstart',
      [touch(2, content, 300), touch(3, content, 200)],
      [touch(2, content, 300), touch(3, content, 200)]
    );
    assert.equal(bsl._internals.getGestures().size, 2, 'both simultaneous fingers are tracked separately');
    assert.equal(bsl._internals.getGestures().get(2).multi, true, 'first simultaneous finger is multi-touch');
    assert.equal(bsl._internals.getGestures().get(3).multi, true, 'second simultaneous finger is multi-touch');
    e = dispatchTouch(
      env.document,
      'touchmove',
      [touch(2, content, 310), touch(3, content, 190)],
      [touch(2, content, 310), touch(3, content, 190)]
    );
    assert.equal(e.preventedCount, 0, 'the simultaneous two-finger gesture is not blocked');
    dispatchTouch(
      env.document,
      'touchend',
      [touch(2, content, 310), touch(3, content, 190)],
      []
    );
    assert.equal(bsl._internals.getGestures().size, 0, 'both gestures cleared when both fingers lift together');

    // A second finger whose touchstart was never observed (e.g. the lock was
    // created mid-gesture) still must not get its pinch blocked.
    dispatchTouch(env.document, 'touchstart', [touch(4, content, 300)]);
    e = dispatchTouch(
      env.document,
      'touchmove',
      [touch(4, content, 310), touch(5, content, 190)],
      [touch(4, content, 310), touch(5, content, 190)]
    );
    assert.equal(e.preventedCount, 0, 'untracked second finger is treated as a multi-touch gesture');
    dispatchTouch(env.document, 'touchend', [touch(4, content, 310)], []);
    bsl.clearAllBodyScrollLocks();
  }

  // ---------------------------------------------------------------------------
  // 4. allowTouchMove only exempts the matched node and only its own gesture
  // ---------------------------------------------------------------------------
  {
    const env = createEnv();
    const bsl = await loadBsl(env);
    const { outerDrawer, innerDrawer, innerScroll, content, plain } = buildDrawers();
    content.dataset.allow = 'yes';
    bsl.disableBodyScroll(outerDrawer, {
      allowTouchMove: el => el && el.dataset && el.dataset.allow === 'yes',
    });
    bsl.disableBodyScroll(innerDrawer);

    // Gesture A starts on the explicitly allowed node.
    dispatchTouch(env.document, 'touchstart', [touch(1, content, 300)]);
    innerScroll.scrollTop = 0;
    outerDrawer.scrollTop = 0;
    let e = dispatchTouch(env.document, 'touchmove', [touch(1, content, 320)]);
    assert.equal(e.preventedCount, 0, 'allowTouchMove node is exempt at the top boundary');
    e = dispatchTouch(env.document, 'touchmove', [touch(1, content, 340)]);
    assert.equal(e.preventedCount, 0, 'exception stays attached to this gesture');
    dispatchTouch(env.document, 'touchend', [touch(1, content, 340)], []);

    // Gesture B starts on a normal node: the exception must not leak across.
    dispatchTouch(env.document, 'touchstart', [touch(2, plain, 300)]);
    e = dispatchTouch(env.document, 'touchmove', [touch(2, plain, 320)]);
    assert.equal(e.preventedCount, 1, 'non-matching node in the same drawer is still locked');
    dispatchTouch(env.document, 'touchend', [touch(2, plain, 320)], []);

    bsl.clearAllBodyScrollLocks();
  }

  // ---------------------------------------------------------------------------
  // 5. Closing the inner drawer mid-gesture leaves the remaining lock effective
  // ---------------------------------------------------------------------------
  {
    const env = createEnv();
    const bsl = await loadBsl(env);
    const { outerDrawer, innerDrawer, innerScroll, content } = buildDrawers();
    bsl.disableBodyScroll(outerDrawer);
    bsl.disableBodyScroll(innerDrawer);

    dispatchTouch(env.document, 'touchstart', [touch(7, content, 300)]);
    // The inner drawer is dismissed while the finger is still down.
    bsl.enableBodyScroll(innerDrawer);
    assert.equal(bsl._internals.getLocks().length, 1, 'only the inner lock is released');
    assert.equal(bsl._internals.getLocks()[0].targetElement, outerDrawer, 'outer lock survives');
    assert.equal(env.document.body.style.overflow, 'hidden', 'body stays locked while a lock remains');
    check(bsl._internals.getGestures().get(7), 'in-flight gesture state is not discarded');

    innerScroll.scrollTop = 0;
    outerDrawer.scrollTop = 0;
    const e = dispatchTouch(env.document, 'touchmove', [touch(7, content, 320)]);
    assert.equal(e.preventedCount, 1, 'remaining outer lock still blocks the page at its boundary');

    dispatchTouch(env.document, 'touchend', [touch(7, content, 320)], []);
    bsl.enableBodyScroll(outerDrawer);
    assert.equal(env.document.body.style.overflow, 'scroll', 'styles restored once the last lock goes');
  }

  // ---------------------------------------------------------------------------
  // 6. Overflow / padding restoration waits for the last lock; duplicate and
  //    unknown unlocks cannot clear other targets
  // ---------------------------------------------------------------------------
  {
    const env = createEnv({ bodyOverflow: 'scroll', bodyPadding: '7px', innerWidth: 100, clientWidth: 85 });
    const bsl = await loadBsl(env);
    const a = createElement('div');
    const b = createElement('div');

    bsl.disableBodyScroll(a, { reserveScrollBarGap: true });
    assert.equal(env.document.body.style.overflow, 'hidden', 'first lock hides body overflow');
    assert.equal(env.document.body.style.paddingRight, '22px', 'scrollbar gap reserved (7 + 15)');

    bsl.disableBodyScroll(b);
    assert.equal(env.document.body.style.paddingRight, '22px', 'second lock does not re-measure padding');

    bsl.enableBodyScroll(a);
    assert.equal(env.document.body.style.overflow, 'hidden', 'overflow stays hidden while b is locked');
    assert.equal(env.document.body.style.paddingRight, '22px', 'padding stays reserved while b is locked');
    assert.equal(bsl._internals.getLocks().length, 1, 'one lock remains');

    bsl.enableBodyScroll(a);
    assert.equal(bsl._internals.getLocks().length, 1, 'repeated unlock of the same target is a no-op');
    assert.equal(env.document.body.style.overflow, 'hidden', 'no-op unlock does not restore styles');

    const unknown = createElement('div');
    bsl.enableBodyScroll(unknown);
    assert.equal(bsl._internals.getLocks().length, 1, 'unknown target does not touch real locks');

    bsl.enableBodyScroll(b);
    assert.equal(env.document.body.style.overflow, 'scroll', 'overflow restored with the final lock');
    assert.equal(env.document.body.style.paddingRight, '7px', 'padding restored with the final lock');
    assert.equal(bsl._internals.getLocks().length, 0, 'all locks gone');

    // clearAllBodyScrollLocks path, including listener and gesture cleanup.
    bsl.disableBodyScroll(a);
    bsl.disableBodyScroll(b);
    dispatchTouch(env.document, 'touchstart', [touch(3, a, 100)]);
    assert.equal(bsl._internals.getGestures().size, 1, 'gesture recorded while locks are active');
    bsl.clearAllBodyScrollLocks();
    assert.equal(env.document.body.style.overflow, 'scroll', 'clearAll restores overflow');
    assert.equal(env.document.body.style.paddingRight, '7px', 'clearAll restores padding');
    assert.equal(bsl._internals.getLocks().length, 0, 'clearAll empties the lock list');
    assert.equal(bsl._internals.getGestures().size, 0, 'clearAll drops in-flight gestures');
    assert.equal(listenerCount(env, 'touchmove'), 0, 'clearAll removes document listeners');
  }

  // ---------------------------------------------------------------------------
  // 7. iOS position-fixed path: scroll position held and restored only at the end
  // ---------------------------------------------------------------------------
  {
    const env = createEnv({ platform: 'iPhone', scrollY: 120, scrollX: 12 });
    const bsl = await loadBsl(env);
    const a = createElement('div');
    const b = createElement('div');

    bsl.disableBodyScroll(a);
    env.window.__flushAnimationFrames();
    assert.equal(env.document.body.style.position, 'fixed', 'iOS body becomes position:fixed');
    assert.equal(env.document.body.style.top, '-120px', 'scroll position is preserved via top');
    assert.equal(env.document.body.style.left, '-12px', 'horizontal scroll position preserved too');

    bsl.disableBodyScroll(b);
    env.window.__flushAnimationFrames();
    assert.equal(env.document.body.style.top, '-120px', 'second lock does not overwrite the captured position');

    bsl.enableBodyScroll(a);
    assert.equal(env.document.body.style.position, 'fixed', 'position held while the second lock lives');
    bsl.enableBodyScroll(b);
    assert.equal(env.document.body.style.position, '', 'position restored after the final unlock');
    assert.deepEqual(env.window.__scrolled, { x: 12, y: 120 }, 'window scroll position restored');

    bsl.disableBodyScroll(a);
    bsl.clearAllBodyScrollLocks();
    assert.equal(bsl._internals.getLocks().length, 0, 'clearAll works on iOS as well');
  }

  // ---------------------------------------------------------------------------
  // 8. Actual scrollable-ancestor selection and touchcancel cleanup
  // ---------------------------------------------------------------------------
  {
    const env = createEnv();
    const bsl = await loadBsl(env);
    const { outerDrawer, innerDrawer, innerScroll, content, plain } = buildDrawers();
    const outside = createElement('div');
    bsl.disableBodyScroll(outerDrawer);
    bsl.disableBodyScroll(innerDrawer);

    assert.equal(bsl._internals.findScrollableAncestor(content), innerScroll, 'nearest scrollable ancestor of content is innerScroll');
    assert.equal(bsl._internals.findScrollableAncestor(plain), innerScroll, 'sibling node resolves to the same area');
    assert.equal(bsl._internals.findScrollableAncestor(innerScroll), innerScroll, 'the scroll area itself is selectable');
    assert.equal(bsl._internals.findScrollableAncestor(innerDrawer), outerDrawer, 'hidden-overflow drawer is skipped, outer area found');
    assert.equal(bsl._internals.findScrollableAncestor(outside), null, 'nodes outside any lock have no scrollable ancestor here');

    assert.equal(bsl._internals.isScrollable(innerScroll), true, 'overflow:auto with overflowing content is scrollable');
    innerScroll.scrollHeight = innerScroll.clientHeight;
    assert.equal(bsl._internals.isScrollable(innerScroll), false, 'no overflowing content means not scrollable');
    innerScroll.scrollHeight = 500;
    innerScroll.__computed.overflowY = 'visible';
    assert.equal(bsl._internals.isScrollable(innerScroll), false, 'overflow:visible never consumes touch scrolling');
    assert.equal(bsl._internals.isScrollable(innerDrawer), false, 'overflow:hidden never consumes touch scrolling');

    dispatchTouch(env.document, 'touchstart', [touch(4, content, 50)]);
    assert.equal(bsl._internals.getGestures().size, 1, 'gesture starts');
    dispatchTouch(env.document, 'touchcancel', [touch(4, content, 60)], []);
    assert.equal(bsl._internals.getGestures().size, 0, 'touchcancel cleans up gesture state');

    bsl.clearAllBodyScrollLocks();
  }

  // ---------------------------------------------------------------------------
  // 9. Production baseline still passes against the rebuilt UMD bundle
  // ---------------------------------------------------------------------------
  {
    const result = spawnSync(process.execPath, [path.join(root, 'task_support/baseline.mjs')], {
      cwd: root,
      encoding: 'utf8',
    });
    assert.equal(result.status, 0, `baseline.mjs failed: ${result.stderr || result.stdout}`);
    assert.match(result.stdout, /PRODUCTION_BASELINE_OK/, 'baseline marker present');

    // The minified UMD bundle exposes the same public surface.
    const minCheck = spawnSync(
      process.execPath,
      [
        '-e',
        "const m=require('./lib/bodyScrollLock.min.js');for(const k of ['disableBodyScroll','enableBodyScroll','clearAllBodyScrollLocks']){if(typeof m[k]!=='function')throw new Error(k)}console.log('MIN_EXPORTS_OK')",
      ],
      { cwd: root, encoding: 'utf8' }
    );
    assert.equal(minCheck.status, 0, minCheck.stderr);
    assert.match(minCheck.stdout, /MIN_EXPORTS_OK/, 'min build exports the public API');

    // The ESM build exposes the same named API and is importable as a module.
    const esmCheck = spawnSync(
      process.execPath,
      [
        '--input-type=module',
        '-e',
        `import('${pathToFileURL(path.join(root, 'lib/bodyScrollLock.esm.js')).href}').then(m => {
          for (const k of ['disableBodyScroll', 'enableBodyScroll', 'clearAllBodyScrollLocks']) {
            if (typeof m[k] !== 'function') throw new Error(k);
          }
          console.log('ESM_EXPORTS_OK');
        });`,
      ],
      { cwd: root, encoding: 'utf8' }
    );
    assert.equal(esmCheck.status, 0, esmCheck.stderr);
    assert.match(esmCheck.stdout, /ESM_EXPORTS_OK/, 'esm build exports the public API');
  }

  // ---------------------------------------------------------------------------
  // 10. Touch demo page executed headlessly through a real DOM (jsdom), with
  //     Touch/TouchEvent and layout shims; no phone or browser is required.
  //     It runs in a child process without task_support/loader.mjs, whose
  //     ESM-rewriting hooks would otherwise break jsdom's CommonJS modules.
  //     Set BSL_RUN_CHROME=1 to additionally drive the same page through the
  //     installed Chromium via task_support/browser.mjs.
  // ---------------------------------------------------------------------------
  {
    const demoHtml = path.join(root, 'demo/index.html');
    check(existsSync(demoHtml), 'demo page exists');
    const demoRun = spawnSync(process.execPath, [path.join(root, 'task_support/run-demo.mjs')], {
      cwd: root,
      encoding: 'utf8',
      timeout: 60000,
      env: process.env,
    });
    assert.equal(demoRun.status, 0, `jsdom demo runner failed:\n${demoRun.stderr || demoRun.stdout}`);
    const demoMatch = demoRun.stdout.match(/TOUCH_DEMO_OK:(\d+)/);
    check(demoMatch, `demo page reported the result marker, got: ${demoRun.stdout.trim()}`);
    const demoCount = Number(demoMatch[1]);
    assert(demoCount >= 20, `demo page must execute a substantial self-check, got ${demoCount}`);
    assert.match(demoRun.stdout, /DEMO_RUNNER_OK/, 'headless demo runner completed cleanly');

    if (process.env.BSL_RUN_CHROME === '1') {
      const chrome = process.env.CHROME_BIN || '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome';
      check(existsSync(chrome), `Set CHROME_BIN to an installed Chromium browser to run ${demoHtml}`);
      const result = spawnSync(
        process.execPath,
        [path.join(root, 'task_support/browser.mjs'), demoHtml, 'TOUCH_DEMO_OK'],
        { cwd: root, encoding: 'utf8', timeout: 90000 }
      );
      assert.equal(result.status, 0, `browser demo suite failed:\n${result.stderr || result.stdout}`);
      assert.match(result.stdout, /TOUCH_DEMO_OK:\d+/, 'demo page reported its assertion count in Chrome');
      assert.match(result.stdout, /BROWSER_CLEANUP_RECORDED/, 'owned browser cleanup was recorded');
    }
  }
};
