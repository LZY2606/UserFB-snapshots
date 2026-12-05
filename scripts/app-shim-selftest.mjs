// scripts/app-shim-selftest.mjs — executes the REAL web/app.js + web/core.js
// in Node against a minimal DOM stub and a fetch stub. It exercises module
// init, sample rendering (hex/ascii template output), the nibble transaction
// keyboard path, the serial mutation queue, undo and range delete wiring
// without a browser or TCP port. The authoritative UI verification remains
// test/browser-demo.mjs (Playwright + real Go server) and scripts/cdp-smoke.mjs
// (system Chrome over CDP pipe).
import assert from 'node:assert/strict';

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const stripTags = (s) => String(s).replace(/<[^>]*>/g, '');

function makeEl(id) {
  const listeners = {};
  return {
    id, tagName: 'DIV', style: {}, dataset: {}, value: '', textContent: '', innerHTML: '', hidden: false,
    scrollTop: 0, scrollHeight: 20000000, clientHeight: 800, clientWidth: 1200, files: [],
    classList: {
      _s: new Set(),
      add(...c) { c.forEach((x) => this._s.add(x)); },
      remove(...c) { c.forEach((x) => this._s.delete(x)); },
      toggle(c, f) { if (f === undefined) f = !this._s.has(c); f ? this._s.add(c) : this._s.delete(c); return f; },
      contains(c) { return this._s.has(c); },
    },
    addEventListener(type, fn) { (listeners[type] ??= []).push(fn); },
    _listeners: listeners,
    setAttribute() {}, getAttribute() { return null; }, appendChild() {}, remove() {}, click() {}, focus() {}, blur() {},
    querySelector() { return null; }, querySelectorAll() { return []; }, closest() { return null; },
  };
}

const byId = new Map();
const docListeners = {};
globalThis.document = {
  getElementById(id) { if (!byId.has(id)) byId.set(id, makeEl(id)); return byId.get(id); },
  addEventListener(type, fn) { (docListeners[type] ??= []).push(fn); },
  createElement() { return makeEl('created'); },
  body: makeEl('body'),
};
globalThis.window = globalThis;
globalThis.addEventListener = () => {};
globalThis.requestAnimationFrame = (cb) => setTimeout(() => cb(Date.now()), 0);
globalThis.cancelAnimationFrame = clearTimeout;

const calls = { sample: 0, rows: 0, byte: 0, del: 0, undo: 0 };
function jsonResp(obj, status = 200) {
  return {
    ok: status < 400, status,
    headers: { get: () => 'application/json' },
    async json() { return obj; },
    async text() { return JSON.stringify(obj); },
  };
}
globalThis.fetch = async (url, opts) => {
  const p = new URL(String(url), 'http://shim').pathname;
  if (p === '/api/sessions/sample' && opts?.method === 'POST') {
    calls.sample++;
    return jsonResp({ id: 'shim1', name: 'firmware-sample.bin', size: 20, rowWidth: 16, undoDepth: 0, createdAt: new Date().toISOString() }, 201);
  }
  if (p.endsWith('/rows')) {
    calls.rows++;
    return jsonResp({
      size: 20, rowWidth: 16, totalRows: 2, start: 0, count: 2,
      rows: [
        { index: 0, offset: 0, bytes: [0x00, 0x7f, 0x80, 0xff, 0x46, 0x49, 0x52, 0x4d, 0x57, 0x41, 0x52, 0x45, 0x2d, 0x56, 0x31, 0x2e] },
        { index: 1, offset: 16, bytes: [0x30, 0x2e, 0x30, 0x0a] },
      ],
    });
  }
  if (p.endsWith('/byte') && opts?.method === 'POST') {
    calls.byte++;
    const b = JSON.parse(opts.body);
    return jsonResp({ size: 20, op: { kind: 'byte', mode: b.mode, offset: b.offset, selBefore: b.selBefore, selAfter: { start: b.offset + 1, end: b.offset + 1 } } });
  }
  if (p.endsWith('/delete') && opts?.method === 'POST') {
    calls.del++;
    const b = JSON.parse(opts.body);
    return jsonResp({ size: 18, op: { kind: 'delete', offset: b.start, selBefore: b.selBefore, selAfter: { start: b.start, end: b.start } } });
  }
  if (p.endsWith('/undo') && opts?.method === 'POST') {
    calls.undo++;
    return jsonResp({ size: 20, op: { kind: 'byte', offset: 0, selBefore: { start: 0, end: 0 }, label: 'commit' } });
  }
  return jsonResp({ error: 'unmocked ' + p }, 404);
};

const APP = new URL('../web/app.js', import.meta.url).href;
await import(APP);
console.log('app.js module loaded without init errors');
const H = globalThis.__HEX_TRAINER__;
assert.ok(H, 'debug handle exposed');

const click = async (id) => {
  const el = byId.get(id);
  for (const fn of el._listeners.click || []) await fn({});
  await sleep(120);
};
const key = (ev) => {
  for (const fn of docListeners.keydown || []) fn({ key: '', target: { tagName: 'BODY' }, preventDefault() {}, ...ev });
};
const pointerOn = (id, offset, shift = false) => {
  const el = byId.get(id);
  const ev = {
    shiftKey: shift, preventDefault() {},
    target: { closest: (s) => (s === '[data-offset]' ? { dataset: { offset: String(offset) } } : null) },
  };
  for (const fn of el._listeners.pointerdown || []) fn(ev);
};

// 1. sample load + both view templates
await click('btn-sample');
await sleep(250);
assert.equal(H.session?.size, 20, 'session opened size 20');
assert.equal(calls.sample, 1, 'sample API called once');
const hexText = stripTags(byId.get('hex-rows').innerHTML);
const asciiText = stripTags(byId.get('ascii-rows').innerHTML);
assert.ok(hexText.includes('007F80FF'), 'hex visible text starts with 007F80FF: ' + hexText.slice(0, 40));
assert.ok(hexText.includes('4649524D574152452D56312E'), 'hex row0 contains FIRMWARE-V1. bytes');
assert.ok(asciiText.includes('....FIRMWARE-V1.'), 'ascii row0 dots + text: ' + asciiText.slice(0, 40));
assert.ok(asciiText.includes('0.0.'), 'ascii incomplete last row 0.0.');
console.log('sample render OK');

// 2. first nibble preview + move cancel
pointerOn('hex-rows', 0);
key({ key: 'a' });
assert.equal(H.state.pending?.high, 0xA, 'pending A');
assert.ok(byId.get('hex-rows').innerHTML.includes('nib preview'), 'preview class rendered');
assert.equal(calls.byte, 0, 'no commit on first nibble');
key({ key: 'ArrowRight' });
assert.equal(H.state.pending, null, 'arrow cancels pending');
assert.equal(H.state.focus, 1, 'focus moved to 1');
console.log('nibble preview/cancel OK');

// 3. A+B completes exactly one committed byte through the queue
pointerOn('hex-rows', 1);
key({ key: 'a' });
key({ key: 'b' });
await sleep(350);
assert.equal(calls.byte, 1, 'exactly one /byte for A+B');
assert.equal(H.state.undoDepth, 1, 'undo depth incremented');
assert.deepEqual(H.state.selection(), { start: 2, end: 2 }, 'caret advanced to 2');
console.log('complete nibble commit OK; byte calls =', calls.byte);

// 4. Ctrl+Z
key({ key: 'z', ctrlKey: true });
await sleep(350);
assert.equal(calls.undo, 1, 'undo API called');
assert.deepEqual(H.state.selection(), { start: 0, end: 0 }, 'undo restores selBefore {0,0}');
console.log('Ctrl+Z undo OK');

// 5. range delete + collapse
pointerOn('hex-rows', 1);
pointerOn('hex-rows', 3, true);
assert.deepEqual(H.state.selection(), { start: 1, end: 3 }, 'shift range [1,3)');
await click('btn-delete');
await sleep(350);
assert.equal(calls.del, 1, 'delete API called');
assert.deepEqual(H.state.selection(), { start: 1, end: 1 }, 'selection collapsed at delete start');
console.log('range delete OK');

// 6. layout/mode switches cancel pending
pointerOn('hex-rows', 0);
key({ key: '5' });
assert.ok(H.state.pending, 'preview armed');
await click('layout-ascii');
assert.equal(H.state.pending, null, 'layout switch cancels pending');
assert.equal(H.layout, 'ascii', 'layout state ascii');
await click('layout-dual');
await click('mode-insert');
assert.equal(H.state.mode, 'insert', 'insert mode');
await click('mode-overwrite');
assert.equal(H.state.mode, 'overwrite', 'overwrite mode');
console.log('layout/mode switching OK');

console.log('APP_SHIM_ALL_OK', JSON.stringify(calls));
