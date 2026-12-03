'use strict';

// Deterministic jsdom + esbuild harness for the asynchronous drop-approval
// feature. Mirrors the loading strategy used by task_support/runtime_smoke.cjs:
// the real `dragula.js` source is bundled with esbuild and evaluated against a
// jsdom window whose globals are installed on the Node global object.

var path = require('path');
var Module = require('module');

var repoRoot = path.resolve(__dirname, '..', '..');
var toolsRequire = Module.createRequire(path.join(repoRoot, '.runtime-tools', 'entry.cjs'));
var JSDOM = toolsRequire('jsdom').JSDOM;
var esbuild = toolsRequire('esbuild');

var bundleCache = null;

function bundleDragula () {
  if (bundleCache) {
    return bundleCache;
  }
  var result = esbuild.buildSync({
    entryPoints: [path.join(repoRoot, 'dragula.js')],
    bundle: true,
    platform: 'node',
    format: 'cjs',
    write: false,
    nodePaths: [path.join(repoRoot, '.runtime-tools', 'node_modules')],
    target: 'es2018'
  });
  bundleCache = result.outputFiles[0].text;
  return bundleCache;
}

var DEFAULT_HTML = [
  '<!doctype html><html><body>',
  '<div id="templates" class="panel templates">',
  '  <div class="tpl" id="tpl-a" data-tpl="a">Template A</div>',
  '  <div class="tpl" id="tpl-b" data-tpl="b">Template B</div>',
  '  <div class="tpl" id="tpl-c" data-tpl="c">Template C</div>',
  '</div>',
  '<div id="board" class="panel board">',
  '  <div class="piece" id="piece-0">Existing piece</div>',
  '</div>',
  '<div id="shelf" class="panel shelf">',
  '  <div class="piece" id="shelf-item">Shelf item</div>',
  '</div>',
  '</body></html>'
].join('');

var GLOBAL_KEYS = [
  'window', 'document', 'navigator', 'Element', 'HTMLElement',
  'HTMLInputElement', 'HTMLSelectElement', 'HTMLTextAreaElement', 'Node',
  'Event', 'CustomEvent', 'MouseEvent', 'MutationObserver',
  'getComputedStyle', 'requestAnimationFrame', 'cancelAnimationFrame',
  'ShadowRoot', 'NodeList', 'HTMLCollection', 'SVGElement', 'DOMParser',
  'addEventListener', 'removeEventListener'
];

function createEnv (options) {
  options = options || {};
  var dom = new JSDOM(options.html || DEFAULT_HTML, {
    url: 'https://approval.test/',
    pretendToBeVisual: true
  });
  var win = dom.window;

  GLOBAL_KEYS.forEach(function (key) {
    if (win[key] === undefined) {
      return;
    }
    var value = win[key];
    if (typeof value === 'function' &&
      ['getComputedStyle', 'requestAnimationFrame', 'cancelAnimationFrame',
        'addEventListener', 'removeEventListener'].indexOf(key) !== -1) {
      value = value.bind(win);
    }
    Object.defineProperty(globalThis, key, {
      value: value,
      configurable: true,
      writable: true
    });
  });

  globalThis.ResizeObserver = class ResizeObserver {
    observe () {}
    unobserve () {}
    disconnect () {}
  };
  win.matchMedia = function () {
    return { matches: false, addListener: function () {}, removeListener: function () {}, addEventListener: function () {}, removeEventListener: function () {} };
  };
  win.scrollTo = function () {};

  // Evaluate the bundle fresh for every environment so module state and the
  // captured `document`/`global` references belong to this jsdom window.
  var moduleObj = { exports: {} };
  var evaluate = new Function('module', 'exports', 'require', bundleDragula());
  evaluate(moduleObj, moduleObj.exports, toolsRequire);
  var dragula = moduleObj.exports;

  var document = win.document;

  function $(id) {
    return document.getElementById(id);
  }

  function flush (ticks) {
    var n = ticks || 3;
    var chain = Promise.resolve();
    for (var i = 0; i < n; i++) {
      chain = chain.then(function () { return new Promise(function (resolve) { setImmediate(resolve); }); });
    }
    return chain;
  }

  function deferred () {
    var resolve;
    var reject;
    var promise = new Promise(function (res, rej) {
      resolve = res;
      reject = rej;
    });
    return { promise: promise, resolve: resolve, reject: reject };
  }

  // Dispatch a legacy-style event with arbitrary properties (the same trick
  // as test/lib/events.js), which dragula's crossvent bindings receive.
  function raise (el, type, props) {
    var event = document.createEvent('Event');
    event.initEvent(type, true, true);
    Object.keys(props || {}).forEach(function (key) {
      event[key] = props[key];
    });
    el.dispatchEvent(event);
    return event;
  }

  // Deterministic geometry + hit testing for full pointer-gesture tests.
  // rects: Map<Element, {left, top, width, height}> in client coordinates.
  function installHitTesting (rects) {
    function rectOf (el) {
      var r = rects.get(el);
      if (r) {
        return {
          left: r.left, top: r.top, width: r.width, height: r.height,
          right: r.left + r.width, bottom: r.top + r.height
        };
      }
      return { left: 0, top: 0, width: 0, height: 0, right: 0, bottom: 0 };
    }
    document.querySelectorAll('*').forEach(function (el) {
      el.getBoundingClientRect = function () { return rectOf(el); };
    });
    var originalElementFromPoint = typeof document.elementFromPoint === 'function'
      ? document.elementFromPoint.bind(document) : null;
    document.elementFromPoint = function (x, y) {
      // Mirror is temporarily hidden via gu-hide; honor that class.
      var candidates = Array.prototype.slice.call(document.querySelectorAll('body *'));
      var hit = null;
      for (var i = 0; i < candidates.length; i++) {
        var el = candidates[i];
        if (el.classList && el.classList.contains('gu-hide')) {
          continue;
        }
        var r = rectOf(el);
        if (x >= r.left && x <= r.right && y >= r.top && y <= r.bottom) {
          hit = el; // later (deeper/topmost in document order) wins
        }
      }
      return hit || (originalElementFromPoint ? originalElementFromPoint(x, y) : null) ||
        document.body; // browsers return <body> (or <html>) for in-viewport gaps
    };
  }

  // Simulate a complete left-button drag from source to target using real
  // document events. Coordinates come from the installed rect map when
  // available, otherwise fixed offsets. Returns nothing; the library drives
  // placement itself through its mousemove handler.
  function simulateDrag (source, target, coords) {
    coords = coords || {};
    var sRect = source.getBoundingClientRect();
    var tRect = target.getBoundingClientRect();
    var sx = coords.sx != null ? coords.sx : sRect.left + sRect.width / 2;
    var sy = coords.sy != null ? coords.sy : sRect.top + sRect.height / 2;
    var tx = coords.tx != null ? coords.tx : tRect.left + tRect.width / 2;
    var ty = coords.ty != null ? coords.ty : tRect.top + tRect.height / 2;

    raise(source, 'mousedown', { which: 1, button: 0, clientX: sx, clientY: sy });
    var steps = coords.steps || 6;
    for (var i = 1; i <= steps; i++) {
      var x = sx + (tx - sx) * (i / steps);
      var y = sy + (ty - sy) * (i / steps);
      raise(document.documentElement, 'mousemove', { which: 1, button: 0, clientX: x, clientY: y });
    }
    raise(target, 'mouseup', { which: 1, button: 0, clientX: tx, clientY: ty });
  }

  function close () {
    try {
      dom.window.close();
    } catch (err) {
      // jsdom window close is best-effort in tests
    }
  }

  return {
    dom: dom,
    win: win,
    document: document,
    dragula: dragula,
    $: $,
    flush: flush,
    deferred: deferred,
    raise: raise,
    installHitTesting: installHitTesting,
    simulateDrag: simulateDrag,
    close: close
  };
}

module.exports = {
  createEnv: createEnv,
  bundleDragula: bundleDragula,
  repoRoot: repoRoot
};
