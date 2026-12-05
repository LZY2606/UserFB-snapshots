// test/dom-smoke.mjs — dev-only runtime smoke for web/app.js.
//
// There is no browser automation dependency in this project and the sandbox
// blocks loopback listen, so this harness loads the REAL web/app.js module
// under a tiny DOM shim, routes its fetch() calls to the REAL Go binary's CLI
// modes (check/trace/replay), and drives the main UI flows:
//   1. boot loads the first example (normal) and renders the all-good state
//   2. switch to the freeze example -> diagnostic card + chain render
//   3. click "单步查看" (delegated click) -> stepper jumps to step 4 frozen
//   4. click "独立重放见证" -> replay verdict rendered
//   5. edit the DSL -> stale banner + stale cards
//   6. "用旧见证重放当前编辑" -> server-side stale refusal rendered
// Run: node test/dom-smoke.mjs
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawnSync } from 'node:child_process';
import { pathToFileURL } from 'node:url';

const root = path.resolve(path.dirname(new URL(import.meta.url).pathname), '..');
const tmp = process.env.TMPDIR || os.tmpdir();
const binDir = path.join(tmp, 'borrowcheck-dom-smoke');
fs.mkdirSync(binDir, { recursive: true });
const bin = path.join(binDir, 'borrowcheck');
const build = spawnSync('go', ['build', '-o', bin, './cmd/borrowcheck'], {
  cwd: root, encoding: 'utf8', timeout: 170000,
  env: { ...process.env, GOTELEMETRY: 'off', GOTOOLCHAIN: 'local' },
});
if (build.status !== 0) {
  console.error('build failed:\n', build.stdout, build.stderr);
  process.exit(1);
}

let failures = 0;
process.on('unhandledRejection', (e) => { console.error('UNHANDLED_REJECTION:', e); process.exit(2); });
function dumpState(tag) {
  console.error(`--- state dump at ${tag} ---`);
  for (const id of ['toast', 'parseStatus', 'parseErrors', 'summaryBar', 'diagnostics', 'stepInfo', 'stepNarrative']) {
    const el = registry.get(id);
    console.error(`[${id}] hidden=${el?.hidden} class=${el?.className} text=${JSON.stringify((el?.textContent || '').slice(0, 300))} html=${(el?.innerHTML || '').slice(0, 300)}`);
  }
}
function check(cond, msg) {
  if (cond) { console.log('  ✓', msg); }
  else { console.error('  ✗', msg); failures++; }
}
const waitFor = async (pred, label, timeout = 15000) => {
  const start = Date.now();
  while (Date.now() - start < timeout) {
    try { if (pred()) return; } catch { /* render mid-flight */ }
    await new Promise((r) => setTimeout(r, 60));
  }
  throw new Error(`timeout waiting for: ${label}`);
};

// ---- minimal DOM shim -----------------------------------------------------
function makeEl(id) {
  const el = {
    id,
    innerHTML: '',
    textContent: '',
    value: '',
    hidden: false,
    disabled: false,
    className: '',
    title: '',
    scrollTop: 0,
    dataset: {},
    style: {},
    children: [],
    _listeners: {},
    classList: {
      _set: new Set(),
      add(...xs) { xs.forEach((x) => this._set.add(x)); el.className = [...this._set].join(' '); },
      remove(...xs) { xs.forEach((x) => this._set.delete(x)); el.className = [...this._set].join(' '); },
      toggle(c, force) { const on = force ?? !this._set.has(c); this[on ? 'add' : 'remove'](c); return on; },
      contains(c) { return this._set.has(c); },
    },
    addEventListener(ev, fn) { (this._listeners[ev] ??= []).push(fn); },
    dispatch(ev, event = {}) { for (const fn of this._listeners[ev] || []) fn(event); },
    appendChild(child) { this.children.push(child); return child; },
    querySelector() { return makeEl('q'); },
    querySelectorAll() { return []; },
    closest() { return null; },
    scrollIntoView() {},
    setAttribute() {},
    remove() {},
    select() {},
  };
  return el;
}
const registry = new Map();
globalThis.document = {
  getElementById(id) { if (!registry.has(id)) registry.set(id, makeEl(id)); return registry.get(id); },
  createElement(tag) { return makeEl('created-' + tag); },
  querySelectorAll() { return []; },
  querySelector() { return makeEl('qs'); },
  execCommand() { return true; },
};
// navigator is provided by Node itself; the clipboard copy path is not driven.

// ---- fetch routed to the real Go binary ----------------------------------
globalThis.fetch = async (url, options = {}) => {
  const u = String(url);
  if (u.endsWith('examples.json')) {
    const text = fs.readFileSync(path.join(root, 'web', 'examples.json'), 'utf8');
    return { ok: true, status: 200, text: async () => text, json: async () => JSON.parse(text) };
  }
  const payload = JSON.parse(options.body);
  let args;
  if (u.includes('/api/check')) args = ['check'];
  else if (u.includes('/api/trace')) args = ['trace'];
  else if (u.includes('/api/replay')) args = ['replay'];
  else throw new Error('unexpected fetch url ' + u);
  const r = spawnSync(bin, args, { input: JSON.stringify(payload), encoding: 'utf8', maxBuffer: 16 * 1024 * 1024 });
  if (r.status !== 0) throw new Error(`CLI ${args} failed: ${r.stderr}`);
  return { ok: true, status: 200, text: async () => r.stdout, json: async () => JSON.parse(r.stdout) };
};

// ---- load the real page controller ---------------------------------------
await import(pathToFileURL(path.join(root, 'web', 'app.js')).href);

const $ = (id) => registry.get(id);
// The shim keeps createElement/appendChild children separate from innerHTML,
// so inspect the whole rendered subtree for card markup.
const subtreeHTML = (id) => {
  const el = registry.get(id);
  if (!el) return '';
  let out = el.innerHTML || '';
  for (const child of el.children || []) {
    out += ' ' + (child.innerHTML || '');
    for (const grand of child.children || []) out += ' ' + (grand.innerHTML || '');
  }
  return out;
};
const diagHTML = () => subtreeHTML('diagnostics');
const waitDiag = async (needle, label) => {
  try {
    await waitFor(() => diagHTML().includes(needle), label);
  } catch (e) {
    dumpState('wait ' + label);
    console.error('diagnostics subtree:\n', diagHTML().slice(0, 2000));
    throw e;
  }
};
console.log('1) boot + normal example');
try {
  await waitFor(() => $('stepInfo')?.innerHTML.includes('步骤 1/7'), 'normal trace rendered');
} catch (e) {
  dumpState('boot timeout');
  throw e;
}
check($('summaryBar').innerHTML.includes('0') && $('summaryBar').innerHTML.includes('违规位置'), 'summary shows 0 violations');
check($('diagnostics').innerHTML.includes('all-good'), 'normal renders all-good panel');
check($('stepGraph').innerHTML.includes('graph-resource') && $('stepGraph').innerHTML.includes('A'), 'stepper graph draws owner A');
check($('stepBindings').innerHTML.includes('bindings-table'), 'bindings table rendered');

console.log('2) switch to freeze example');
$('exampleSelect').value = 'freeze';
$('exampleSelect').dispatch('change', { target: { value: 'freeze' } });
await waitDiag('独占引用被子引用冻结', 'freeze card rendered');
check(diagHTML().includes('第 4 条'), 'card loc badge 第 4 条');
check(diagHTML().includes('A') && diagHTML().includes('p') && diagHTML().includes('c'), 'chain A→p→c in card');
check(diagHTML().includes('witness-box') && diagHTML().includes('wrank') && diagHTML().includes('最小条件见证'), 'witness block rendered');
check($('flagMatrix').innerHTML.includes('matrix-cell') || $('flagMatrix').children.length > 0, 'flag matrix rendered');

console.log('3) delegated click: 单步查看该见证');
const diagEl = $('diagnostics');
const clickAction = (action, loc) => diagEl.dispatch('click', {
  target: {
    closest(sel) {
      if (sel.startsWith('button')) {
        return {
          disabled: false,
          dataset: { action },
          closest(cardSel) { return cardSel === '.diag-card' ? { dataset: { loc: String(loc) } } : null; },
        };
      }
      return null;
    },
  },
});
clickAction('step', 3);
await waitFor(() => $('stepInfo').innerHTML.includes('步骤 4/6'), 'stepper at step 4');
check($('stepInfo').innerHTML.includes('write p'), 'step 4 is write p');
check($('stepNarrative').className.includes('bad'), 'narrative marked bad');
check($('stepNarrative').textContent.includes('冻结'), 'narrative explains freeze');
check($('stepGraph').innerHTML.includes('frozen'), 'graph marks p frozen');

console.log('4) delegated click: 独立重放见证');
clickAction('replay', 3);
await waitFor(() => $('rv-3')?.innerHTML.includes('独立重放复现'), 'replay verdict rendered');
check($('rv-3').className.includes('good'), 'replay verdict is good');
check($('rv-3').innerHTML.includes('未调用分析器'), 'verdict mentions independent replayer');

console.log('5) edit DSL -> stale state');
$('dslInput').value = `own A
own B
if b
  mut A as r
else
  mut B as r
end
if b
  write B
else
  write A
end
`;
$('dslInput').dispatch('input');
check($('staleBanner').hidden === false, 'stale banner shown after edit');
check(diagHTML().includes('旧版本见证'), 'cards marked stale');

console.log('6) stale proof against edited program');
$('verifyStaleBtn').dispatch('click');
await waitFor(() => $('staleVerdict').textContent.includes('拒绝'), 'server refuses old witness');
check($('staleVerdict').className.includes('rejected'), 'stale verdict styled rejected');

console.log(failures ? `\nDOM_SMOKE_FAILED (${failures})` : '\nDOM_SMOKE_OK');
process.exit(failures ? 1 : 0);
