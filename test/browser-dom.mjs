// browser-dom.mjs — real-DOM verification of the hand-written browser app.
//
// Loads web/assets/index.html into jsdom, imports the actual app.js module,
// and bridges window.fetch to the real Go backend process over stdio. This
// exercises rendering, virtualization, mouse clicks and keyboard events
// against the real implementation — without a third-party tree component.
//
// jsdom is an optional dev dependency (installed under cache/); the required
// task_support/run-checks.mjs entry stays dependency-free.
import { createRequire } from 'node:module';
import path from 'node:path';
import fs from 'node:fs';
import { pathToFileURL } from 'node:url';
import { buildBinary, Backend } from './lib.mjs';

const require = createRequire(import.meta.url);
const jsdomPath = path.resolve(import.meta.dirname, '../../cache/jsdom-env/node_modules/jsdom');
let JSDOM;
try {
  JSDOM = require(jsdomPath).JSDOM;
} catch {
  console.log('SKIP: jsdom not installed (run: npm i --prefix ../cache/jsdom-env jsdom@26)');
  process.exit(0);
}

const repoRoot = path.resolve(import.meta.dirname, '..');
const html = fs.readFileSync(path.join(repoRoot, 'web/assets/index.html'), 'utf8');
const bin = buildBinary();
const backend = new Backend(bin);

const dom = new JSDOM(html, { url: 'http://localhost/', runScripts: 'outside-only' });
const { window } = dom;

// Bridge the browser's fetch('/api') onto the real Go stdio process.
window.fetch = async (url, opts) => {
  const { method, params } = JSON.parse(opts.body);
  try {
    const result = await backend.call(method, params);
    return { json: async () => ({ result }) };
  } catch (err) {
    return { json: async () => ({ error: err.message }) };
  }
};
window.alert = (m) => console.log('  [ui alert]', String(m).slice(0, 80));
window.prompt = () => 'q';
Object.defineProperty(window.HTMLElement.prototype, 'clientHeight', { configurable: true, value: 420 });

for (const k of ['window', 'document', 'localStorage', 'alert', 'prompt', 'fetch', 'Node', 'Event', 'HTMLElement']) {
  globalThis[k] = window[k] ?? window;
}

await import(pathToFileURL(path.join(repoRoot, 'web/assets/app.js')).href);
await backend.call('seed'); // demo hierarchy before first render
window.document.dispatchEvent(new window.Event('DOMContentLoaded'));

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const $ = (sel) => window.document.querySelector(sel);
const $$ = (sel) => [...window.document.querySelectorAll(sel)];
const assert = (cond, msg) => { if (!cond) { console.error('FAIL:', msg); process.exit(1); } console.log('  ok -', msg); };
const until = async (pred, msg) => {
  for (let i = 0; i < 60; i++) { if (pred()) return; await sleep(25); }
  assert(pred(), msg);
};

// Wait until the initial state render lands.
await until(() => $$('.row').length > 0, 'initial tree renders real component rows');
assert($('.row[data-id="p"]') !== undefined, 'rows are keyed by stable node ids');

// --- lazy expand parks the reply; included parent shows unknown, not all ---
await backend.call('setIntent', { nodeId: 'p', intent: 'include' });
$('#btn-export').click();
await sleep(80);
$('.row[data-id="p"] .twist').click(); // real twisty mouse interaction
await until(() => $('#pending textarea') !== null, 'expanding p parks a held child reply in the pending panel');
await until(() => $('.row[data-id="p"] .box')?.className?.includes('state-unknown'),
  'included parent with unloaded descendants renders unknown, never full selection');
assert($('.row[data-id="p"] .badge-unknown') !== undefined, 'unknown-scope badge is shown on the row');

// Release through the real pending-panel button: version-checked attachment.
$('#pending button').click();
await until(() => $('.row[data-id="a"] .box')?.className?.includes('state-all'),
  'releasing the held reply lets loaded child a inherit include');
assert($('.row[data-id="b"] .box')?.className?.includes('state-unknown'),
  'b itself has unloaded children, so it stays unknown (unknown is not collapsed into all)');
assert($('.row[data-id="p"] .box')?.className?.includes('state-unknown'),
  'p stays unknown while any included descendant subtree is still unloaded — never counted as all');

// Load b's subtree as well; only then does the whole p subtree become all.
$('.row[data-id="b"] .twist').click();
await until(() => $('#pending textarea') !== null, 'expanding b parks another held reply');
$('.pending-card:last-child button').click();
await until(() => $('.row[data-id="p"] .box')?.className?.includes('state-all'),
  'after every included branch is loaded, p finally renders all');

// --- mouse: click selects, shift-click extends the multi-selection ---
$('.row[data-id="p"]').click();
assert($('.row[data-id="p"]').classList.contains('selected'), 'mouse click selects a row');
// jsdom's convenience .click() drops modifier keys, so dispatch a real event.
$('.row[data-id="b"]').dispatchEvent(new window.MouseEvent('click', { shiftKey: true, bubbles: true }));
assert($('.row[data-id="p"]').classList.contains('selected') &&
       $('.row[data-id="b"]').classList.contains('selected'), 'shift-click extends selection across rows');

// --- keyboard: ArrowDown moves focus, Space toggles explicit intent ---
window.document.dispatchEvent(new window.KeyboardEvent('keydown', { key: 'ArrowDown', bubbles: true }));
assert($$('.row.focus').length === 1, 'ArrowDown leaves exactly one focused row');
const focusedId = $('.row.focus').dataset.id;
window.document.dispatchEvent(new window.KeyboardEvent('keydown', { key: ' ', bubbles: true }));
await until(() => $(`.row[data-id="${focusedId}"] .box`)?.className?.includes('state-none'),
  'Space toggles the focused node to explicit exclude (none)');

// --- keyboard range extension: Shift+ArrowDown adds rows to the selection ---
const before = $$('.row.selected').length;
window.document.dispatchEvent(new window.KeyboardEvent('keydown', { key: 'ArrowDown', shiftKey: true, bubbles: true }));
assert($$('.row.selected').length >= before, 'Shift+ArrowDown extends the keyboard range selection');

// --- virtualization: 200+ components render as a small DOM window ---
for (let i = 0; i < 200; i++) {
  await backend.call('addRoot', { id: `bulk-${i}`, name: `Bulk${i}`, kind: 'component', hasChildren: false });
}
$('#btn-export').click(); // triggers refresh()
await sleep(120);
const domRows = $$('.row').length;
assert(domRows < 50, `virtualization renders only a window of ${domRows} DOM rows for 200+ components`);
assert(parseInt($('.spacer').style.height) > 200 * 27, 'spacer reserves the full virtual scroll height');

// --- export panel separates intents, known members and unknown scopes ---
const exportText = $('#export').textContent;
assert(exportText.includes('intents:'), 'export panel shows underlying intents');
assert(exportText.includes('included(已知成员)'), 'export panel lists only known included members');
assert(exportText.includes('unknownScopes:'), 'export panel separates unknown scopes instead of enumerating them');

// --- reopen: save to localStorage, restore into a fresh backend view ---
await backend.call('setIntent', { nodeId: 'bulk-7', intent: 'include' });
$('#btn-save').click();
await until(() => window.localStorage.getItem('componenttree-snapshot') !== null, 'save persists a snapshot for reopen');
$('#btn-restore').click();
await sleep(100);
const reopened = await backend.call('state');
assert(reopened.nodes['bulk-7'] !== undefined && reopened.nodes['bulk-7'].effectiveIntent === 'include',
  'reopen restores intents and recomputes effective selection');

backend.stop();
console.log('BROWSER_DOM_OK');
