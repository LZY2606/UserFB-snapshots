'use strict';

// End-to-end smoke for approval.html: loads the real page (and the rebuilt
// dist/dragula.js browserify bundle) inside jsdom, installs deterministic
// geometry/hit-test stubs (jsdom has no layout), then drives the page's own
// scripted scenarios and asserts the same outcomes as test/async-approval.cjs.
//
// Run: node test/approval-page.cjs

var test = require('node:test');
var assert = require('node:assert/strict');
var path = require('path');
var Module = require('module');

var repoRoot = path.resolve(__dirname, '..');
var toolsRequire = Module.createRequire(path.join(repoRoot, '.runtime-tools', 'entry.cjs'));
var { JSDOM } = toolsRequire('jsdom');

function wait (ms) {
  return new Promise(function (resolve) { setTimeout(resolve, ms); });
}

function injectStubs (window) {
  window.eval([
    '(function () {',
    '  var layout = {',
    '    "tpl-panel": { left: 0, top: 0, width: 260, height: 300 },',
    '    "compose-board": { left: 320, top: 0, width: 360, height: 400 },',
    '    "sync-left": { left: 0, top: 500, width: 300, height: 160 },',
    '    "sync-right": { left: 340, top: 500, width: 300, height: 160 }',
    '  };',
    '  var tplRects = {',
    '    basic: { left: 12, top: 12, width: 236, height: 48 },',
    '    chart: { left: 12, top: 72, width: 236, height: 48 },',
    '    form: { left: 12, top: 132, width: 236, height: 48 },',
    '    gallery: { left: 12, top: 192, width: 236, height: 48 }',
    '  };',
    '  function norm (r) { return { left: r.left, top: r.top, width: r.width, height: r.height,',
    '    right: r.left + r.width, bottom: r.top + r.height }; }',
    '  var zero = { left: 0, top: 0, width: 0, height: 0, right: 0, bottom: 0 };',
    '  function rectOf (el) {',
    '    if (!el || el.nodeType !== 1) { return zero; }',
    '    if (el.id && layout[el.id]) { return norm(layout[el.id]); }',
    '    var t = el.getAttribute && el.getAttribute("data-tpl");',
    '    if (t && tplRects[t]) { return norm(tplRects[t]); }',
    '    if (el.classList && el.classList.contains("tpl")) { return norm(tplRects.basic); }',
    '    if (el.classList && el.classList.contains("piece")) { return { left: 332, top: 12, width: 336, height: 44, right: 668, bottom: 56 }; }',
    '    return zero;',
    '  }',
    '  window.Element.prototype.getBoundingClientRect = function () { return rectOf(this); };',
    '  document.elementFromPoint = function (x, y) {',
    '    var candidates = Array.prototype.slice.call(document.querySelectorAll("body *"));',
    '    var hit = document.body;',
    '    for (var i = 0; i < candidates.length; i++) {',
    '      var el = candidates[i];',
    '      if (el.classList && el.classList.contains("gu-hide")) { continue; }',
    '      var r = rectOf(el);',
    '      if (x >= r.left && x <= r.right && y >= r.top && y <= r.bottom) { hit = el; }',
    '    }',
    '    return hit;',
    '  };',
    '})();'
  ].join('\n'));
}

async function loadPage () {
  var dom = await JSDOM.fromFile(path.join(repoRoot, 'approval.html'), {
    runScripts: 'dangerously',
    resources: 'usable',
    pretendToBeVisual: true
  });
  var window = dom.window;
  for (var i = 0; i < 50; i++) {
    if (window.ApprovalDemo && typeof window.dragula === 'function') { break; }
    await wait(50);
  }
  assert.ok(window.ApprovalDemo, 'page controller exposed window.ApprovalDemo');
  assert.equal(typeof window.dragula, 'function', 'dist bundle exposed global dragula');
  injectStubs(window);
  return dom;
}

test('approval.html script: second approves first, first rejects later', async function (t) {
  var dom = await loadPage();
  t.after(function () { dom.window.close(); });
  var window = dom.window;
  var document = window.document;

  await window.ApprovalDemo.scriptOrder();
  await wait(100);

  var state = window.ApprovalDemo.getState();
  assert.equal(state.pending.length, 0, 'no pending ops remain');
  assert.equal(state.approvedCount, 1, 'one approval committed');
  assert.equal(state.closedCount, 1, 'one rejection closed');

  var board = document.getElementById('compose-board');
  assert.ok(board, 'board still exists after order script');
  var boardTexts = Array.prototype.map.call(board.querySelectorAll('.tpl, .piece'), function (el) {
    return el.textContent;
  });
  assert.ok(boardTexts.some(function (text) { return text.indexOf('图表区块') !== -1; }),
    'second (chart) approved clone remains in board');
  assert.ok(!boardTexts.some(function (text) { return text.indexOf('基础卡片') !== -1; }),
    'first (basic) rejected placeholder removed');

  // Source templates are all still present and untouched.
  assert.equal(document.querySelectorAll('#tpl-panel .tpl').length, 4);

  // Queue rows reflect the scripted terminal states.
  var badges = Array.prototype.map.call(document.querySelectorAll('#pending-queue .badge'),
    function (b) { return b.textContent; });
  assert.deepEqual(badges.sort(), ['approved', 'rejected']);
  assert.equal(document.querySelectorAll('.gu-mirror').length, 0);
  assert.ok(document.getElementById('event-log').textContent.indexOf('脚本完成') !== -1);
});

test('approval.html script: target deleted settles the pending op as lost', async function (t) {
  var dom = await loadPage();
  t.after(function () { dom.window.close(); });
  var window = dom.window;
  var document = window.document;

  await window.ApprovalDemo.scriptTargetDeleted();
  await wait(100);

  var state = window.ApprovalDemo.getState();
  assert.equal(state.boardConnected, false, 'page tracked board removal');
  assert.equal(state.pending.length, 0, 'deleted-target op settled');
  assert.equal(document.getElementById('compose-board'), null, 'board node removed');

  var badges = Array.prototype.map.call(document.querySelectorAll('#pending-queue .badge'),
    function (b) { return b.textContent; });
  assert.deepEqual(badges, ['lost']);
  assert.ok(document.getElementById('event-log').textContent.indexOf('target-removed') !== -1);

  // The sync-mode demo drake still exists and its containers are intact.
  assert.ok(document.getElementById('sync-left'));
  assert.ok(document.getElementById('sync-right'));
});
