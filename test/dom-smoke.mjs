// test/dom-smoke.mjs — dependency-free DOM-shim smoke for the native browser
// app (web/app.mjs). It executes boot() with a minimal in-process DOM and
// drives the real UI code paths: editor tree (including if branches),
// diagnostic cards + borrow chains, the independent replay button, the
// stepper graph/timeline, witness saving and example loading.
//
// This is NOT a substitute for a real browser (see README "浏览器操作说明"),
// but it catches wiring/import/runtime errors in the browser module under
// Node and is invoked by test/checks.mjs. Run directly: node test/dom-smoke.mjs

import { pathToFileURL } from 'node:url';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

process.on('unhandledRejection', (e) => { console.error('UNHANDLED_REJECTION', e); process.exit(1); });

let failures = 0;
function assert(cond, msg) {
  if (!cond) { console.error('SMOKE_FAIL:', msg); failures++; process.exitCode = 1; }
  else console.log('SMOKE_OK:', msg);
}

class ClassList {
  constructor() { this.set = new Set(); }
  add(...cs) { cs.forEach((c) => c && this.set.add(c)); }
  remove(...cs) { cs.forEach((c) => this.set.delete(c)); }
  toggle(c, force) {
    if (force === undefined) { this.set.has(c) ? this.set.delete(c) : this.set.add(c); }
    else if (force) this.set.add(c); else this.set.delete(c);
  }
  contains(c) { return this.set.has(c); }
}

class El {
  constructor(tag) {
    this.tagName = String(tag).toUpperCase();
    this.className = '';
    this._text = '';
    this._innerHTML = '';
    this.value = '';
    this.style = {};
    this.dataset = {};
    this.children = [];
    this.listeners = {};
    this.classList = new ClassList();
    this.attributes = {};
    this.title = '';
    this.spellcheck = false;
    this.type = '';
    this.checked = false;
    this.files = [];
    this.parentNode = null;
  }
  get textContent() { return this._text; }
  set textContent(v) { this._text = String(v ?? ''); }
  get innerHTML() { return this._innerHTML; }
  set innerHTML(v) { this._innerHTML = String(v); this.children = []; }
  scrollIntoView() {}
  click() { (this.listeners.click || []).forEach((fn) => fn({ preventDefault() {}, target: this })); }
  addEventListener(t, fn) { (this.listeners[t] ??= []).push(fn); }
  removeEventListener() {}
  setAttribute(k, v) { this.attributes[k] = v; }
  getAttribute(k) { return this.attributes[k] ?? null; }
  appendChild(c) { this.children.push(c); c.parentNode = this; return c; }
  append(...cs) { cs.forEach((c) => this.appendChild(c)); }
  remove() { if (this.parentNode) this.parentNode.children = this.parentNode.children.filter((c) => c !== this); }
  querySelector(sel) { return findAll(this, sel)[0] || null; }
  querySelectorAll(sel) { return findAll(this, sel); }
}

function matches(el, sel) {
  if (!(el instanceof El)) return false;
  const s = sel.trim();
  const am = s.match(/^\[([\w-]+)="(.*)"\]$/);
  if (am) {
    const [, attr, raw] = am;
    const want = raw.replace(/\\(.)/g, '$1');
    const got = el.dataset[attr] ?? el.attributes[attr];
    return got === want;
  }
  if (s.startsWith('#')) return el.attributes.__id === s.slice(1);
  if (s.startsWith('.')) return el.className.split(/\s+/).includes(s.slice(1));
  if (s.startsWith('[') && s.endsWith(']')) {
    const attr = s.slice(1, -1);
    return el.dataset[attr] !== undefined || el.attributes[attr] !== undefined;
  }
  return el.tagName === s.toUpperCase();
}

function findAll(root, sel) {
  const parts = sel.split(',').map((x) => x.trim());
  const out = [];
  const walk = (el) => {
    for (const c of el.children) {
      if (parts.some((p) => matches(c, p))) out.push(c);
      walk(c);
    }
  };
  walk(root);
  return out;
}

const textOf = (e) => {
  if (!e) return '';
  let t = e._text || e._innerHTML || '';
  for (const c of e.children) t += textOf(c);
  return t;
};
const walkAll = (e, acc = []) => { acc.push(e); e.children.forEach((c) => walkAll(c, acc)); return acc; };
const tick = (ms) => new Promise((r) => setTimeout(r, ms));

async function main() {
  const html = fs.readFileSync(path.join(ROOT, 'web', 'index.html'), 'utf8');
  const byId = new Map();
  const body = new El('body');
  for (const m of html.matchAll(/id="([^"]+)"/g)) {
    const e = new El('div');
    e.attributes.__id = m[1];
    e.id = m[1];
    byId.set(m[1], e);
    body.appendChild(e);
  }
  for (const m of html.matchAll(/<button[^>]*class="tab[^"]*"[^>]*data-tab="([^"]+)"[^>]*>/g)) {
    const t = new El('button'); t.className = 'tab'; t.dataset.tab = m[1]; body.appendChild(t);
  }
  for (const m of html.matchAll(/<div[^>]*class="tab-pane[^"]*"[^>]*data-pane="([^"]+)"[^>]*>/g)) {
    const p = new El('div'); p.className = 'tab-pane'; p.dataset.pane = m[1]; body.appendChild(p);
  }

  globalThis.document = {
    body,
    createElement: (tag) => new El(tag),
    createTextNode: (text) => { const e = new El('#text'); e._text = String(text); e.nodeType = 3; return e; },
    querySelector(sel) {
      if (sel.startsWith('#')) return byId.get(sel.slice(1)) || null;
      return findAll(body, sel)[0] || null;
    },
    querySelectorAll(sel) {
      if (sel.startsWith('#')) { const e = byId.get(sel.slice(1)); return e ? [e] : []; }
      return findAll(body, sel);
    },
  };
  globalThis.localStorage = {
    _m: new Map(),
    getItem(k) { return this._m.has(k) ? this._m.get(k) : null; },
    setItem(k, v) { this._m.set(k, String(v)); },
    removeItem(k) { this._m.delete(k); },
  };
  globalThis.CSS = { escape: (s) => String(s).replace(/[^A-Za-z0-9_-]/g, (c) => '\\' + c) };

  await import(pathToFileURL(path.join(ROOT, 'web', 'app.mjs')).href);
  await tick(900);

  // ---- Phase 1: initial counterexample (freeze) ----
  const tree = byId.get('docTree');
  assert(tree.children.length === 6, `editor rendered 6 counterexample rows (got ${tree.children.length})`);
  assert(byId.get('examplesRow').children.length === 4, '4 example buttons rendered');
  const diagList = byId.get('diagList');
  assert(diagList.children.length === 1, `1 diagnostic card rendered (got ${diagList.children.length})`);
  const card = diagList.children[0];
  const allEls = walkAll(card);
  assert(allEls.some((e) => textOf(e).includes('FROZEN_BY_CHILD')), 'card shows FROZEN_BY_CHILD code');
  const chainNodes = allEls.filter((e) => e.className.includes('chain-node'));
  assert(chainNodes.length === 3, `borrow chain rendered 3 nodes (got ${chainNodes.length})`);
  assert(textOf(card).includes('最小条件见证'), 'witness block present');

  const replayBtn = allEls.find((e) => e.tagName === 'BUTTON' && textOf(e).includes('独立重放核对'));
  assert(!!replayBtn, 'independent replay button exists');
  replayBtn.click();
  await tick(500);
  const verdict = allEls.find((e) => e.className.includes('replay-verdict'));
  assert(verdict && verdict.className.includes('ok'), `client replay verdict ok (class=${verdict?.className})`);
  assert((verdict?._innerHTML || '').includes('独立重放复现'), 'verdict confirms reproduction');

  const stepBtn = allEls.find((e) => e.tagName === 'BUTTON' && textOf(e).includes('单步看冻结'));
  assert(!!stepBtn, 'stepper entry button exists');
  stepBtn.click();
  await tick(500);
  assert(byId.get('graphView').children.length > 0, 'graph view rendered nodes');
  assert(byId.get('timeline').children.length === 6, `timeline has 6 steps (got ${byId.get('timeline').children.length})`);
  assert(textOf(byId.get('stepInfo')).includes('write p'), 'step info targets the violating write p');
  assert(textOf(byId.get('bindingsView')).includes('frozen'), 'bindings table shows frozen status');

  byId.get('stepNext').click(); byId.get('stepNext').click();
  byId.get('stepViolation').click();
  await tick(60);
  assert(byId.get('stepCounter')._text.includes('4 / 6'), `jump-to-violation lands on 4/6 (got ${byId.get('stepCounter')._text})`);

  const saveBtn = allEls.find((e) => e.tagName === 'BUTTON' && textOf(e).includes('保存见证'));
  saveBtn.click();
  await tick(120);
  assert(byId.get('savedList').children.length === 1, 'saved witness card appears');
  assert(byId.get('savedCount')._text === '1', 'saved badge = 1');

  // ---- Phase 2: recovery example with correlated if branches ----
  const exampleButtons = byId.get('examplesRow').children;
  const recoveryBtn = exampleButtons[2];
  assert(textOf(recoveryBtn).includes('相关分支'), 'third example is 相关分支');
  recoveryBtn.click();
  await tick(900);

  const treeEls = walkAll(byId.get('docTree'));
  assert(treeEls.filter((e) => e.className.includes('if-card')).length === 2, 'two if cards rendered');
  const condInputs = treeEls.filter((e) => e.tagName === 'INPUT' && e.className.includes('cond-input'));
  assert(condInputs.length === 2 && condInputs.every((i) => i.value === 'b'), 'both if conditions bound to b');
  assert(treeEls.filter((e) => e.className.includes('branch-block')).length === 4, 'four then/else branch blocks');

  const diagText = textOf(byId.get('diagList'));
  assert(byId.get('diagList').children.length === 1 && diagText.includes('全部 2 条开关路径均合法'),
    'recovery shows clean all-paths state');
  assert(byId.get('diagCount')._text === '0', 'diagnostic badge reset to 0');
  const pathRows = byId.get('pathList').children;
  assert(pathRows.length === 2, `paths tab lists 2 valuations (got ${pathRows.length})`);

  pathRows[0].click(); // {b:false}
  await tick(500);
  let tl = byId.get('timeline').children;
  assert(tl.length === 6, `recovery b=false trace has 6 steps (got ${tl.length})`);
  tl[tl.length - 1].click(); // final write A
  await tick(80);
  const graphText = textOf(byId.get('graphView'));
  assert(graphText.includes('B') && graphText.includes('r'), `graph shows r rooted at B on b=false path`);
  assert(textOf(byId.get('stepInfo')).includes('write A'), 'last b=false step is write A');
  assert(byId.get('stepInfo').className.includes('good'), 'write A step is legal (green)');
  tl = byId.get('timeline').children;
  tl[3].click(); // mut B as r
  await tick(80);
  assert(textOf(byId.get('stepInfo')).includes('mut B as r'), 'stepper moves to the r binding step');

  // ---- Phase 3: material borrow-program witness card ----
  exampleButtons[3].click();
  await tick(900);
  const cards3 = byId.get('diagList').children;
  assert(cards3.length === 1, 'borrow-switch renders 1 diagnostic card');
  const card3Text = textOf(cards3[0]);
  assert(card3Text.includes('!b') && card3Text.includes('B'), 'borrow-switch witness !b chain root B shown');

  if (failures === 0) console.log('DOM_SMOKE_OK');
  else { console.error(`DOM_SMOKE_FAILED (${failures})`); process.exit(1); }
}

main().catch((e) => { console.error('DOM_SMOKE_CRASH', e); process.exit(1); });
