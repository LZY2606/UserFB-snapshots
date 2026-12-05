'use strict';

/**
 * Real-browser checks for the responsive dock mode.
 *
 * Run with:
 *   node --test test/responsive-dock.test.cjs
 *
 * A Chromium binary is required. Candidate binaries are resolved from
 * CHROME_BIN, the Playwright browser caches, and common desktop install
 * locations; the first one that actually launches is used.
 */

const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { test, before, after } = require('node:test');

function loadFromTaskSupport(name) {
  const local = path.join(__dirname, '..', 'task_support', 'node_modules', name);
  if (fs.existsSync(local)) {
    return require(local);
  }
  return require(name);
}

const { chromium } = loadFromTaskSupport('playwright-core');
const { buildSync } = loadFromTaskSupport('esbuild');

const REPO = path.join(__dirname, '..');
const CSS = fs.readFileSync(path.join(REPO, 'index.css'), 'utf8');
const BUNDLE = buildSync({
  entryPoints: [path.join(REPO, 'index.js')],
  bundle: true,
  write: false,
  format: 'iife',
  globalName: 'Slideout',
  platform: 'browser',
}).outputFiles[0].text;

function isExecutable(file) {
  try {
    fs.accessSync(file, fs.constants.X_OK);
    return true;
  } catch (e) {
    return false;
  }
}

function newestIn(dir, prefix, suffixes) {
  let entries = [];
  try {
    entries = fs.readdirSync(dir);
  } catch (e) {
    return [];
  }
  const found = [];
  entries
    .filter(function(name) { return name.indexOf(prefix) === 0; })
    .sort()
    .reverse()
    .forEach(function(name) {
      suffixes.forEach(function(suffix) {
        const candidate = path.join(dir, name, suffix);
        if (isExecutable(candidate)) {
          found.push(candidate);
        }
      });
    });
  return found;
}

function chromiumCandidates() {
  const candidates = [];
  if (process.env.CHROME_BIN) {
    candidates.push(process.env.CHROME_BIN);
  }

  const caches = [
    process.env.PLAYWRIGHT_BROWSERS_PATH,
    path.join(os.homedir(), 'Library', 'Caches', 'ms-playwright'),
    path.join(os.homedir(), '.cache', 'ms-playwright'),
  ].filter(Boolean);

  for (const cache of caches) {
    candidates.push.apply(candidates, newestIn(cache, 'chromium_headless_shell-', [
      'chrome-headless-shell-mac-arm64/chrome-headless-shell',
      'chrome-headless-shell-mac-x64/chrome-headless-shell',
      'chrome-headless-shell-linux64/chrome-headless-shell',
      'chrome-headless-shell-win64/chrome-headless-shell.exe',
    ]));
    candidates.push.apply(candidates, newestIn(cache, 'chromium-', [
      'chrome-mac-arm64/Google Chrome for Testing.app/Contents/MacOS/Google Chrome for Testing',
      'chrome-mac-x64/Google Chrome for Testing.app/Contents/MacOS/Google Chrome for Testing',
      'chrome-linux/chrome',
      'chrome-win/chrome.exe',
    ]));
  }

  [
    '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
    '/Applications/Chromium.app/Contents/MacOS/Chromium',
    '/usr/bin/google-chrome',
    '/usr/bin/chromium',
    '/usr/bin/chromium-browser',
  ].forEach(function(candidate) {
    candidates.push(candidate);
  });

  try {
    const bundled = chromium.executablePath();
    if (bundled) {
      candidates.push(bundled);
    }
  } catch (e) {
    // No browser registry available.
  }

  return candidates.filter(function(candidate, index) {
    return isExecutable(candidate) && candidates.indexOf(candidate) === index;
  });
}

let browser = null;
let page = null;
let cdp = null;
let launchError = null;

async function launchBrowser() {
  const candidates = chromiumCandidates();
  if (candidates.length === 0) {
    throw new Error(
      'No Chromium binary found. Set CHROME_BIN to a Chrome/Chromium executable.'
    );
  }
  const argSets = [
    ['--no-sandbox', '--disable-gpu'],
    // Some confined CI sandboxes deny the Mach bootstrap service that Chrome's
    // multi-process startup needs; single process keeps the same web platform.
    ['--no-sandbox', '--disable-gpu', '--single-process', '--no-zygote'],
  ];
  let lastError = null;
  for (const executablePath of candidates) {
    for (const args of argSets) {
      try {
        return await chromium.launch({ headless: true, executablePath, args, timeout: 60000 });
      } catch (error) {
        lastError = error;
      }
    }
  }
  throw lastError;
}

before(async function() {
  try {
    browser = await launchBrowser();
  } catch (error) {
    launchError = error;
    return;
  }
  // One page is reused by every test so the suite also works with browsers
  // that only support a single renderer process.
  page = await browser.newPage({ viewport: { width: 480, height: 640 }, hasTouch: true });
  cdp = await page.context().newCDPSession(page);
  await page.setContent('<!doctype html><html><body>ready</body></html>');
});

after(async function() {
  if (page) {
    await page.close().catch(function() {});
    page = null;
  }
  if (browser) {
    await browser.close().catch(function() {});
    browser = null;
  }
});

function fixture(side, extraCss) {
  return '<!doctype html><html lang="en"><head><meta charset="utf-8"><style>' +
    'html,body{margin:0;padding:0}' +
    CSS +
    '#panel{padding:0}' +
    '#menu{padding:0}' +
    (extraCss || '') +
    '</style></head><body>' +
    '<nav id="menu" class="menu">' + '<p>menu line</p>'.repeat(120) + '</nav>' +
    '<main id="panel" class="panel">' +
    '<input id="note" value="abcdefghij" style="font-size:20px">' +
    '<div id="article">' + '<p>article line for reading</p>'.repeat(160) + '</div>' +
    '</main>' +
    '<script>' + BUNDLE + ';window.__Slideout=Slideout;</script>' +
    '<script>window.__attachEvents=function(instance){' +
    'window.__events=[];' +
    '["beforeopen","open","beforeclose","close","translatestart","translate","translateend"].forEach(function(name){' +
    'instance.on(name,function(){window.__events.push(name)});' +
    '});' +
    'instance.on("modechange",function(mode){window.__events.push("modechange:"+mode)});' +
    '};</script>' +
    '</body></html>';
}

async function loadPage(options) {
  options = options || {};
  await page.evaluate(function() {
    if (window.__s && typeof window.__s.destroy === 'function') {
      window.__s.destroy();
    }
    window.__s = null;
  }).catch(function() {});
  await page.setViewportSize({ width: options.width || 480, height: options.height || 640 });
  await wait(60);
  await page.setContent(fixture(options.side, options.css));
  await page.evaluate(function(opts) {
    window.__s = new window.__Slideout({
      panel: document.getElementById('panel'),
      menu: document.getElementById('menu'),
      side: opts.side,
      padding: opts.padding,
      dockAt: opts.dockAt,
      duration: opts.duration,
      tolerance: 70,
      touch: opts.touch,
    });
    window.__attachEvents(window.__s);
  }, {
    side: options.side || 'left',
    padding: options.padding || 200,
    dockAt: options.dockAt === null ? null : (typeof options.dockAt === 'number' ? options.dockAt : 720),
    duration: options.duration || 80,
    touch: options.touch === undefined ? true : options.touch,
  });
}

function wait(ms) {
  return new Promise(function(resolve) { setTimeout(resolve, ms); });
}

async function events() {
  return page.evaluate(function() { return window.__events.slice(); });
}

async function touch(type, x, y, id) {
  await cdp.send('Input.dispatchTouchEvent', {
    type: type,
    touchPoints: type === 'touchEnd' ? [] : [{ x: x, y: y, id: id || 1, radiusX: 2, radiusY: 2, force: 1 }],
  });
}

async function waitForEvent(name, timeout) {
  const deadline = Date.now() + (timeout || 3000);
  while (Date.now() < deadline) {
    const list = await events();
    if (list.indexOf(name) !== -1) {
      return true;
    }
    await wait(15);
  }
  return false;
}

// Returns true when the browser could not be started so the caller can skip.
async function requireBrowser(t) {
  if (launchError) {
    t.skip('Chromium could not be launched: ' + String(launchError.message).split('\n')[0] +
      ' (set CHROME_BIN to a Chrome/Chromium binary)');
    return true;
  }
  return false;
}

test('narrow viewport keeps the original overlay behaviour when dockAt is omitted', async function(t) {
  if (await requireBrowser(t)) { return; }
  await loadPage({ touch: false, dockAt: null });
  await page.evaluate(function() { document.getElementById('note').focus(); });

  await page.evaluate(function() { window.__s.open(); });
  assert.equal(await page.evaluate(function() { return window.__s.isOpen(); }), true);
  assert.equal(await page.evaluate(function() { return window.__s.panel.style.transform; }), 'translateX(200px)');
  assert.equal(await page.evaluate(function() { return document.documentElement.className; }), 'slideout-open');
  assert.ok(await waitForEvent('open'));

  await page.setViewportSize({ width: 1100, height: 640 });
  await wait(60);
  assert.equal(await page.evaluate(function() { return window.__s._mode; }), 'overlay');
  assert.equal(await page.evaluate(function() { return document.documentElement.classList.contains('slideout-docked'); }), false);
  assert.equal(await page.evaluate(function() { return window.__s.panel.style.marginLeft; }), '');
  assert.equal(await page.evaluate(function() { return getComputedStyle(document.documentElement).overflow; }), 'hidden');
  assert.deepEqual(await events(), ['beforeopen', 'open']);

  await page.evaluate(function() { window.__s.close(); });
  assert.ok(await waitForEvent('close'));
  assert.equal(await page.evaluate(function() { return window.__s.panel.style.transform; }), '');
  assert.equal(await page.evaluate(function() { return document.documentElement.className; }), '');
  assert.deepEqual(await events(), ['beforeopen', 'open', 'beforeclose', 'close']);
});

test('wide viewport docks the menu on each side and shrinks the panel instead of translating it', async function(t) {
  if (await requireBrowser(t)) { return; }
  for (const side of ['left', 'right']) {
    await loadPage({ side: side });
    assert.equal(await page.evaluate(function() { return window.__s._mode; }), 'overlay');
    assert.deepEqual(await events(), [], 'initial layout must not emit modechange');

    const opened = await page.evaluate(function() {
      const s = window.__s;
      s.open();
      return { open: s.isOpen(), transform: s.panel.style.transform, html: document.documentElement.className };
    });
    assert.equal(opened.open, true);
    assert.equal(opened.transform, side === 'left' ? 'translateX(200px)' : 'translateX(-200px)');
    assert.equal(opened.html, 'slideout-open');

    await page.setViewportSize({ width: 1000, height: 640 });
    await wait(60);

    const state = await page.evaluate(function() {
      const s = window.__s;
      const panel = s.panel.getBoundingClientRect();
      const menu = s.menu.getBoundingClientRect();
      return {
        mode: s._mode,
        isOpen: s.isOpen(),
        html: document.documentElement.className,
        transform: s.panel.style.transform,
        menuDisplay: getComputedStyle(s.menu).display,
        menuOverflow: getComputedStyle(s.menu).overflowY,
        panelOverflow: getComputedStyle(s.panel).overflowY,
        pageOverflow: getComputedStyle(document.documentElement).overflow,
        panel: { left: Math.round(panel.left), right: Math.round(panel.right), width: Math.round(panel.width) },
        menu: { left: Math.round(menu.left), right: Math.round(menu.right), width: Math.round(menu.width) },
        viewportWidth: document.documentElement.clientWidth,
      };
    });

    assert.equal(state.mode, 'docked');
    assert.equal(state.isOpen, false, 'docked mode is not open');
    assert.equal(state.html, 'slideout-docked slideout-docked-' + side);
    assert.equal(state.transform, '', 'panel must not keep an overlay translation');
    assert.equal(state.menuDisplay, 'block');
    assert.equal(state.menuOverflow, 'auto');
    assert.equal(state.panelOverflow, 'auto');
    assert.equal(state.pageOverflow, 'visible', 'no slideout-open page scroll lock may remain');
    assert.equal(state.panel.width, state.viewportWidth - 200, 'panel loses exactly the padding width');
    if (side === 'left') {
      assert.equal(state.menu.left, 0);
      assert.equal(state.menu.width, 200);
      assert.equal(state.panel.left, 200);
    } else {
      assert.equal(state.menu.right, state.viewportWidth);
      assert.equal(state.menu.width, 200);
      assert.equal(state.panel.right, state.viewportWidth - 200);
    }
    assert.deepEqual(await events(), ['beforeopen', 'modechange:docked'], 'no stale open event after docking');
  }
});

test('docked panel and menu scroll independently while focus and selection survive mode changes', async function(t) {
  if (await requireBrowser(t)) { return; }
  await loadPage({ side: 'left' });
  await page.evaluate(function() {
    const input = document.getElementById('note');
    input.focus();
    input.setSelectionRange(1, 6);
    window.scrollTo(0, 120);
  });

  await page.setViewportSize({ width: 1000, height: 640 });
  await wait(60);

  const beforeState = await page.evaluate(function() {
    const s = window.__s;
    const input = document.getElementById('note');
    return {
      panelScrollHeight: s.panel.scrollHeight,
      panelClientHeight: s.panel.clientHeight,
      menuScrollHeight: s.menu.scrollHeight,
      menuClientHeight: s.menu.clientHeight,
      panelScroll: s.panel.scrollTop,
      menuScroll: s.menu.scrollTop,
      focused: document.activeElement === input,
      selection: [input.selectionStart, input.selectionEnd],
      pageScroll: window.scrollY,
      pageOverflow: getComputedStyle(document.documentElement).overflow,
    };
  });
  assert.ok(beforeState.panelScrollHeight > beforeState.panelClientHeight, 'panel content must overflow for a real scrollbar');
  assert.ok(beforeState.menuScrollHeight > beforeState.menuClientHeight, 'menu content must overflow for a real scrollbar');
  assert.equal(beforeState.panelScroll, 120, 'page scroll carries into the docked panel');
  assert.equal(beforeState.menuScroll, 0);
  assert.equal(beforeState.focused, true);
  assert.deepEqual(beforeState.selection, [1, 6]);
  assert.equal(beforeState.pageOverflow, 'visible');

  await page.evaluate(function() {
    window.__s.panel.scrollTop = 460;
    window.__s.menu.scrollTop = 380;
  });
  const scrolled = await page.evaluate(function() {
    return {
      panel: window.__s.panel.scrollTop,
      menu: window.__s.menu.scrollTop,
      page: window.scrollY,
    };
  });
  assert.equal(scrolled.panel, 460, 'panel scrolls independently');
  assert.equal(scrolled.menu, 380, 'menu scrolls independently');
  assert.equal(scrolled.page, 0, 'the document itself stays fixed');

  await page.setViewportSize({ width: 480, height: 640 });
  await wait(80);

  const back = await page.evaluate(function() {
    const s = window.__s;
    const input = document.getElementById('note');
    return {
      mode: s._mode,
      isOpen: s.isOpen(),
      html: document.documentElement.className,
      transform: s.panel.style.transform,
      panelStyle: s.panel.getAttribute('style'),
      menuStyle: s.menu.getAttribute('style'),
      pageScroll: window.scrollY,
      menuScroll: s.menu.scrollTop,
      focused: document.activeElement === input,
      selection: [input.selectionStart, input.selectionEnd],
    };
  });
  assert.equal(back.mode, 'overlay');
  assert.equal(back.isOpen, false);
  assert.equal(back.html, '');
  assert.equal(back.transform, '');
  assert.equal(back.panelStyle, '');
  assert.equal(back.menuStyle, '');
  assert.equal(back.pageScroll, 460, 'docked panel scroll carries back to the page');
  // The overlay menu is display:none while closed, so its scrollTop cannot be
  // read back here; the component keeps it and reapplies it when visible.
  assert.equal(await page.evaluate(function() { return window.__s._dockMenuScroll; }), 380,
    'menu scroll position is retained for the overlay menu');
  assert.equal(back.focused, true, 'focus must survive the mode change');
  assert.deepEqual(back.selection, [1, 6], 'text selection must survive the mode change');

  await page.setViewportSize({ width: 1000, height: 640 });
  await wait(60);
  const again = await page.evaluate(function() {
    return { panel: window.__s.panel.scrollTop, menu: window.__s.menu.scrollTop };
  });
  assert.equal(again.panel, 460);
  assert.equal(again.menu, 380);
});

test('dragging across the breakpoint cancels the old touch and only the current gesture completes', async function(t) {
  if (await requireBrowser(t)) { return; }
  // Load at a width that is explicitly below the breakpoint.
  await page.setContent('<!doctype html><html><body>reset</body></html>');
  await page.setViewportSize({ width: 480, height: 640 });
  await loadPage({ side: 'left' });
  assert.equal(await page.evaluate(function() { return document.documentElement.clientWidth; }), 480);

  await touch('touchStart', 80, 160);
  await touch('touchMove', 220, 160);
  await wait(20);
  const midway = await page.evaluate(function() {
    return {
      moved: window.__s._moved,
      transform: window.__s.panel.style.transform,
      html: document.documentElement.className,
      intent: window.__s._overlayOpened,
    };
  });
  assert.equal(midway.moved, true);
  assert.equal(midway.transform, 'translateX(140px)');

  await page.setViewportSize({ width: 1000, height: 640 });
  await wait(40);

  // The old finger keeps moving and lifts while the layout is docked.
  await touch('touchMove', 400, 160);
  await touch('touchEnd', 400, 160);
  await wait(80);

  const docked = await page.evaluate(function() {
    return {
      mode: window.__s._mode,
      transform: window.__s.panel.style.transform,
      html: document.documentElement.className,
      moved: window.__s._moved,
      isOpen: window.__s.isOpen(),
    };
  });
  assert.equal(docked.mode, 'docked');
  assert.equal(docked.transform, '');
  assert.equal(docked.html, 'slideout-docked slideout-docked-left');
  assert.equal(docked.moved, false);
  assert.equal(docked.isOpen, false);
  assert.deepEqual(await events(), ['translatestart', 'translate', 'modechange:docked'],
    'the in-flight drag may only update the panel; the stale touch must not complete');

  await page.setViewportSize({ width: 480, height: 640 });
  await wait(80);

  const restored = await page.evaluate(function() {
    return {
      mode: window.__s._mode,
      isOpen: window.__s.isOpen(),
      intent: window.__s._overlayOpened,
      html: document.documentElement.className,
      transform: window.__s.panel.style.transform,
    };
  });
  assert.equal(restored.mode, 'overlay');
  assert.equal(restored.isOpen, false, 'an unfinished drag must not become an open intent');
  assert.equal(restored.intent, false);
  assert.equal(restored.html, '');
  assert.equal(restored.transform, '');

  // A fresh gesture in the narrow layout is the current mobile operation.
  await touch('touchStart', 80, 160);
  await touch('touchMove', 260, 160);
  await touch('touchEnd', 260, 160);
  assert.ok(await waitForEvent('translateend'));
  assert.ok(await waitForEvent('open'));
  const finished = await page.evaluate(function() {
    return { isOpen: window.__s.isOpen(), transform: window.__s.panel.style.transform };
  });
  assert.equal(finished.isOpen, true);
  assert.equal(finished.transform, 'translateX(200px)');
});

test('widening during open or close animations lands docked without stale toggle events', async function(t) {
  if (await requireBrowser(t)) { return; }
  await page.setViewportSize({ width: 480, height: 640 });
  await page.setContent('<!doctype html><html><body>reset</body></html>');
  await loadPage({ side: 'left', duration: 240 });

  // Interrupt an opening animation.
  await page.evaluate(function() { window.__s.open(); });
  await wait(60);
  await page.setViewportSize({ width: 1000, height: 640 });
  await wait(380);

  let list = await events();
  assert.deepEqual(list, ['beforeopen', 'modechange:docked'], 'no outdated open event may fire');
  let state = await page.evaluate(function() {
    return {
      mode: window.__s._mode,
      isOpen: window.__s.isOpen(),
      intent: window.__s._overlayOpened,
      transition: window.__s.panel.style.transition,
      transform: window.__s.panel.style.transform,
      pageOverflow: getComputedStyle(document.documentElement).overflow,
    };
  });
  assert.equal(state.mode, 'docked');
  assert.equal(state.isOpen, false);
  assert.equal(state.intent, true, 'the interrupted open intent is still remembered');
  assert.equal(state.transition, '');
  assert.equal(state.transform, '');
  assert.equal(state.pageOverflow, 'visible');

  await page.setViewportSize({ width: 480, height: 640 });
  await wait(80);
  state = await page.evaluate(function() {
    return {
      mode: window.__s._mode,
      isOpen: window.__s.isOpen(),
      html: document.documentElement.className,
      transform: window.__s.panel.style.transform,
    };
  });
  assert.equal(state.mode, 'overlay');
  assert.equal(state.isOpen, true, 'the last mobile open intent is restored');
  assert.equal(state.html, 'slideout-open');
  assert.equal(state.transform, 'translateX(200px)');
  list = await events();
  assert.deepEqual(list, ['beforeopen', 'modechange:docked', 'modechange:overlay'],
    'mode changes must not masquerade as toggle events');

  // Interrupt a closing animation.
  await page.evaluate(function() { window.__events.length = 0; window.__s.close(); });
  await wait(60);
  await page.setViewportSize({ width: 1000, height: 640 });
  await wait(380);
  state = await page.evaluate(function() {
    return {
      mode: window.__s._mode,
      isOpen: window.__s.isOpen(),
      intent: window.__s._overlayOpened,
      pageOverflow: getComputedStyle(document.documentElement).overflow,
      transition: window.__s.panel.style.transition,
    };
  });
  assert.equal(state.mode, 'docked');
  assert.equal(state.isOpen, false);
  assert.equal(state.intent, false);
  assert.equal(state.pageOverflow, 'visible');
  assert.equal(state.transition, '');
  list = await events();
  assert.deepEqual(list, ['beforeclose', 'modechange:docked'], 'no outdated close event may fire');

  await page.setViewportSize({ width: 480, height: 640 });
  await wait(80);
  state = await page.evaluate(function() {
    return { mode: window.__s._mode, isOpen: window.__s.isOpen(), html: document.documentElement.className };
  });
  assert.equal(state.mode, 'overlay');
  assert.equal(state.isOpen, false, 'the last mobile close intent is restored');
  assert.equal(state.html, '');
});

test('docked open, close and toggle return the instance without changing intent or emitting toggles', async function(t) {
  if (await requireBrowser(t)) { return; }
  // Enter wide with a remembered open intent from the mobile layout.
  await loadPage({ side: 'left' });
  await page.evaluate(function() { window.__s.open(); });
  await wait(220);
  await page.setViewportSize({ width: 1000, height: 640 });
  await wait(60);

  const docked = await page.evaluate(function() {
    window.__events.length = 0;
    const s = window.__s;
    const before = { open: s.isOpen(), intent: s._overlayOpened };
    const r1 = s.open();
    const r2 = s.close();
    const r3 = s.toggle();
    return {
      before: before,
      after: { open: s.isOpen(), intent: s._overlayOpened },
      returnsInstance: [r1 === s, r2 === s, r3 === s],
      events: window.__events.slice(),
    };
  });
  assert.equal(docked.after.open, false, 'isOpen() is false while docked');
  assert.equal(docked.after.intent, true, 'intent is untouched');
  assert.deepEqual(docked.returnsInstance, [true, true, true]);
  assert.deepEqual(docked.events, [], 'no toggle events while docked');

  await page.setViewportSize({ width: 480, height: 640 });
  await wait(80);
  const back = await page.evaluate(function() {
    return { isOpen: window.__s.isOpen(), html: document.documentElement.className };
  });
  assert.equal(back.isOpen, true, 'the remembered mobile intent returns');
  assert.equal(back.html, 'slideout-open');
});

test('each real crossing emits one modechange and rapid crossings stay consistent', async function(t) {
  if (await requireBrowser(t)) { return; }
  await loadPage({ side: 'left' });
  assert.deepEqual(await events(), [], 'construction is silent');

  await page.setViewportSize({ width: 1000, height: 640 });
  await wait(50);
  await page.setViewportSize({ width: 480, height: 640 });
  await wait(50);
  assert.deepEqual(await events(), ['modechange:docked', 'modechange:overlay']);

  await page.evaluate(function() { window.__events.length = 0; });
  for (let i = 0; i < 5; i += 1) {
    await page.setViewportSize({ width: 1000, height: 640 });
    assert.ok(await waitForEvent('modechange:docked'), 'docked crossing ' + i);
    assert.deepEqual(await events(), ['modechange:docked'], 'exactly one docked event', i);
    await page.evaluate(function() { window.__events.length = 0; });
    await page.setViewportSize({ width: 480, height: 640 });
    assert.ok(await waitForEvent('modechange:overlay'), 'overlay crossing ' + i);
    assert.deepEqual(await events(), ['modechange:overlay'], 'exactly one overlay event', i);
    await page.evaluate(function() { window.__events.length = 0; });
  }
  const list = await events();
  assert.deepEqual(list, [], 'no duplicate or leftover mode events after rapid crossings');
  const state = await page.evaluate(function() {
    return {
      mode: window.__s._mode,
      html: document.documentElement.className,
      isOpen: window.__s.isOpen(),
      pageOverflow: getComputedStyle(document.documentElement).overflow,
    };
  });
  assert.equal(state.mode, 'overlay');
  assert.equal(state.html, '');
  assert.equal(state.isOpen, false);
  assert.equal(state.pageOverflow, 'visible');
});

test('destroy removes dock layout, stops resize and timer events, and allows recreation', async function(t) {
  if (await requireBrowser(t)) { return; }
  await page.evaluate(function() {
    if (window.__s && typeof window.__s.destroy === 'function') {
      window.__s.destroy();
    }
    window.__s = null;
  }).catch(function() {});
  await page.setViewportSize({ width: 480, height: 640 });
  await page.setContent('<!doctype html><html><body>reset</body></html>');
  await page.setContent(fixture('left'));
  await page.evaluate(function() {
    // Pre-existing inline layout must survive the round trip untouched.
    const panel = document.getElementById('panel');
    panel.style.color = 'rgb(1, 2, 3)';
    panel.style.marginLeft = '7px';
    const input = document.getElementById('note');
    input.focus();
    input.setSelectionRange(0, 4);
    window.__s = new window.__Slideout({
      panel: panel,
      menu: document.getElementById('menu'),
      side: 'left',
      padding: 200,
      dockAt: 720,
      duration: 200,
      touch: true,
    });
    window.__attachEvents(window.__s);
  });

  await page.setViewportSize({ width: 1000, height: 640 });
  await wait(60);
  assert.equal(await page.evaluate(function() { return window.__s._mode; }), 'docked');

  await page.evaluate(function() {
    window.__events.length = 0;
    window.__s.open(); // start a timer that destroy must cancel
    window.__s.destroy();
  });
  const destroyed = await page.evaluate(function() {
    const panel = document.getElementById('panel');
    const menu = document.getElementById('menu');
    return {
      panelStyle: panel.getAttribute('style'),
      menuStyle: menu.getAttribute('style'),
      html: document.documentElement.className,
      marginLeft: panel.style.marginLeft,
      height: panel.style.height,
      menuDisplay: menu.style.display,
      menuWidth: menu.style.width,
      openClass: document.documentElement.classList.contains('slideout-open'),
      focused: document.activeElement === document.getElementById('note'),
      selection: [document.getElementById('note').selectionStart, document.getElementById('note').selectionEnd],
    };
  });
  assert.equal(destroyed.panelStyle, 'color: rgb(1, 2, 3); margin-left: 7px;', 'original inline layout restored');
  assert.equal(destroyed.menuStyle, '');
  assert.equal(destroyed.html, '');
  assert.equal(destroyed.marginLeft, '7px');
  assert.equal(destroyed.height, '');
  assert.equal(destroyed.menuDisplay, '');
  assert.equal(destroyed.menuWidth, '');
  assert.equal(destroyed.openClass, false);
  assert.equal(destroyed.focused, true);
  assert.deepEqual(destroyed.selection, [0, 4]);

  // Resize and the destroyed timer must stay silent.
  await page.setViewportSize({ width: 480, height: 640 });
  await wait(300);
  await page.setViewportSize({ width: 1000, height: 640 });
  await wait(300);
  assert.deepEqual(await events(), [], 'destroyed instance must not emit');

  // Recreate on the same nodes.
  await page.evaluate(function() {
    window.__s = new window.__Slideout({
      panel: document.getElementById('panel'),
      menu: document.getElementById('menu'),
      side: 'right',
      padding: 200,
      dockAt: 720,
      duration: 60,
      touch: false,
    });
    window.__attachEvents(window.__s);
  });
  assert.equal(await page.evaluate(function() { return window.__s._mode; }), 'docked');
  const recreatedDocked = await page.evaluate(function() {
    const panel = document.getElementById('panel');
    const menu = document.getElementById('menu');
    const p = panel.getBoundingClientRect();
    const m = menu.getBoundingClientRect();
    return {
      panelRight: Math.round(p.right),
      menuRight: Math.round(m.right),
      menuLeft: Math.round(m.left),
      pageOverflow: getComputedStyle(document.documentElement).overflow,
      classes: menu.className,
    };
  });
  assert.equal(recreatedDocked.menuLeft, 800, 'new instance docks on its right side');
  assert.equal(recreatedDocked.menuRight, 1000);
  assert.equal(recreatedDocked.panelRight, 800);
  assert.equal(recreatedDocked.pageOverflow, 'visible');
  assert.equal(recreatedDocked.classes.indexOf('slideout-menu-left'), -1, 'stale side class removed');

  await page.setViewportSize({ width: 480, height: 640 });
  await wait(60);
  assert.equal(await page.evaluate(function() { return window.__s._mode; }), 'overlay');
  assert.deepEqual(await events(), ['modechange:overlay']);

  await page.evaluate(function() { window.__s.open(); });
  assert.ok(await waitForEvent('open'));
  const narrow = await page.evaluate(function() {
    return { isOpen: window.__s.isOpen(), transform: window.__s.panel.style.transform };
  });
  assert.equal(narrow.isOpen, true);
  assert.equal(narrow.transform, 'translateX(-200px)');

  await page.setViewportSize({ width: 1000, height: 640 });
  await wait(60);
  assert.equal(await page.evaluate(function() { return window.__s._mode; }), 'docked');
  await page.evaluate(function() { window.__s.destroy(); });
  assert.equal(await page.evaluate(function() { return document.getElementById('panel').getAttribute('style'); }),
    'color: rgb(1, 2, 3); margin-left: 7px;');
  assert.equal(await page.evaluate(function() { return document.getElementById('menu').getAttribute('style'); }), '');
});
