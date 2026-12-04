// Real browser demo for the notebook editor, driven through the Chrome
// DevTools Protocol (no npm dependencies). It clicks the actual UI controls
// and asserts what the page shows.
//
// Prerequisites (run outside a sandbox that forbids listening):
//   1. Start the Go server:  go run ./cmd/notebook -data data/demo.json
//   2. Run:                  node test/browser-demo.mjs
//
// Environment:
//   NOTEBOOK_URL   default http://127.0.0.1:8787
//   CHROME_BIN     optional path to Chrome/Chromium
//
// Exit code 0 means every UI assertion passed; 2 means no browser was found;
// 1 means the demo started but an assertion or page action failed.
import {spawn} from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import assert from 'node:assert/strict';
import {findBrowser} from './checks-lib.mjs';

const URL_BASE = process.env.NOTEBOOK_URL || 'http://127.0.0.1:8787';
const chrome = process.env.CHROME_BIN || findBrowser();
if (!chrome) {
  console.error('browser-demo: no Chrome/Chromium found; set CHROME_BIN.');
  process.exit(2);
}

const profile = fs.mkdtempSync(path.join(os.tmpdir(), 'nb-chrome-'));
const proc = spawn(chrome, [
  '--headless=new', '--disable-gpu', '--no-first-run', '--no-default-browser-check',
  '--remote-debugging-port=0', '--user-data-dir=' + profile,
  '--window-size=1280,900', 'about:blank'
], {stdio: 'ignore'});

let ws = null, seq = 0;
const pending = new Map();

function cleanup(code) {
  try { ws && ws.close(); } catch (_) {}
  try { proc.kill('SIGTERM'); } catch (_) {}
  try { fs.rmSync(profile, {recursive: true, force: true}); } catch (_) {}
  process.exit(code);
}

proc.on('error', (e) => { console.error('browser-demo: cannot launch:', e.message); cleanup(2); });

async function waitForPage() {
  const devFile = path.join(profile, 'DevToolsActivePort');
  let port = 0;
  for (let i = 0; i < 100; i++) {
    if (fs.existsSync(devFile)) {
      const txt = fs.readFileSync(devFile, 'utf8').split('\n');
      if (txt[0]) { port = Number(txt[0]); break; }
    }
    await new Promise(r => setTimeout(r, 100));
  }
  if (!port) throw new Error('Chrome did not expose DevToolsActivePort (port binding blocked?)');
  for (let i = 0; i < 100; i++) {
    const pages = await fetch(`http://127.0.0.1:${port}/json/list`).then(r => r.json());
    const page = pages.find(p => p.type === 'page');
    if (page && page.webSocketDebuggerUrl) return page.webSocketDebuggerUrl;
    await new Promise(r => setTimeout(r, 100));
  }
  throw new Error('no page target from Chrome');
}

function connect(url) {
  return new Promise((resolve, reject) => {
    ws = new WebSocket(url);
    ws.addEventListener('open', () => resolve(), {once: true});
    ws.addEventListener('error', () => reject(new Error('CDP websocket failed')), {once: true});
    ws.addEventListener('message', (ev) => {
      const msg = JSON.parse(ev.data);
      const p = pending.get(msg.id);
      if (p) { pending.delete(msg.id); msg.error ? p.reject(new Error(msg.error.message)) : p.resolve(msg.result); }
    });
  });
}

function send(method, params = {}) {
  const id = ++seq;
  return new Promise((resolve, reject) => {
    pending.set(id, {resolve, reject});
    ws.send(JSON.stringify({id, method, params}));
  });
}

async function evaluate(expr) {
  const r = await send('Runtime.evaluate', {expression: expr, awaitPromise: true, returnByValue: true});
  if (r.exceptionDetails) throw new Error('page JS error: ' + (r.exceptionDetails.exception?.description || r.exceptionDetails.text));
  return r.result.value;
}

async function waitFor(js, message, tries = 150) {
  for (let i = 0; i < tries; i++) {
    if (await evaluate(js)) return;
    await new Promise(r => setTimeout(r, 100));
  }
  throw new Error('timeout waiting for: ' + message);
}

async function click(sel) {
  await evaluate(`(() => { const el = document.querySelector(${JSON.stringify(sel)});
    if (!el) throw new Error('missing ${sel}'); el.click(); })()`);
}
async function setExpr(cellId, text) {
  await evaluate(`(() => { const el = document.querySelector('.cell[data-id="${cellId}"] .expr');
    if (!el) throw new Error('missing expr for ${cellId}');
    el.focus(); el.value = ${JSON.stringify(text)};
    el.dispatchEvent(new Event('change', {bubbles: true})); })()`);
}
async function setSelect(cellId, value) {
  await evaluate(`(() => { const el = document.querySelector('.cell[data-id="${cellId}"] .delaySel');
    if (!el) throw new Error('missing delay for ${cellId}');
    el.value = ${JSON.stringify(value)}; el.dispatchEvent(new Event('change', {bubbles: true}); })()`);
}
const badge = (id) => evaluate(`document.querySelector('[data-testid="status:${id}"]')?.textContent || ''`);
const output = (id) => evaluate(`document.querySelector('[data-testid="output:${id}"]')?.textContent || ''`);
const historyRows = (id) => evaluate(`document.querySelectorAll('[data-testid="history:${id}"] tbody tr').length`);


async function main() {
  const url = await waitForPage();
  await connect(url);
  await send('Runtime.enable');
  await send('Page.enable');
  await send('Page.navigate', {url: URL_BASE + '/'});
  await waitFor(`window.__notebook && document.querySelectorAll('.cell').length > 0`, 'editor loaded');
  // Use IDs a/b from the seed; ensure the page really has them.
  await waitFor(`document.querySelector('.cell[data-id="a"]') && document.querySelector('.cell[data-id="b"]')`, 'seed cells a,b');

  // 1. Seed: a=1 (0), b=a+1 (250). Run b.
  await click(`[data-id="b"] button.primary`);
  await waitFor(`document.querySelector('[data-testid="status:b"]')?.textContent === '运行中'`, 'b running');
  assert.equal(await badge('b'), '运行中', 'b running');
  await waitFor(`document.querySelector('[data-testid="release:250"]').disabled === true`, 'release 250 disabled while waiting');
  assert.equal(await evaluate(`document.querySelector('[data-testid="release:250"]').disabled`), true,
    '250 bucket cannot be released while b waits');

  // 2. Release 0 bucket: a becomes latest, b still running.
  await click(`[data-testid="release:0"]`);
  await waitFor(`document.querySelector('[data-testid="status:a"]')?.textContent === '最新'`, 'a latest');
  assert.equal(await badge('a'), '最新', 'a latest');
  assert.match(await output('a'), /= 1$/, 'a shows 1');
  assert.equal(await badge('b'), '运行中', 'b still running');

  // 3. Edit upstream a=5 → a and b stale.
  await setExpr('a', '5');
  await waitFor(`document.querySelector('[data-testid="status:b"]')?.textContent === '过期'`, 'b stale');
  assert.equal(await badge('a'), '过期', 'a stale after edit');
  assert.equal(await badge('b'), '过期', 'b stale after edit');

  // 4. Release the old 250 reply: b stays stale, value 2 only in history.
  await click(`[data-testid="release:250"]`);
  await waitFor(`document.querySelector('[data-testid="status:b"]')?.textContent === '过期'`, 'b still stale');
  assert.equal(await badge('b'), '过期', 'late success did not overwrite current output');
  const bOut = await output('b');
  assert.ok(!/= 2/.test(bOut), 'old value 2 is not the current output: ' + bOut);
  await evaluate(`document.querySelector('.cell[data-id="b"] details').open = true`);
  const rows = await evaluate(`[...document.querySelectorAll('[data-testid="history:b"] tbody tr')].map(r => r.textContent)`);
  assert.ok(rows.some(r => r.includes('成功') && r.includes('2')), 'history contains old success 2');

  // 5. Run b again: latest = 6.
  await click(`[data-id="b"] button.primary`);
  await click(`[data-testid="release:0"]`);
  await waitFor(`document.querySelector('[data-testid="release:250"]')?.disabled === false`, 'new 250 reply ready');
  await click(`[data-testid="release:250"]`);
  await waitFor(`document.querySelector('[data-testid="status:b"]')?.textContent === '最新'`, 'b latest');
  assert.match(await output('b'), /= 6$/, 'b recomputed to 6');

  // 6. Cycle: a=b+1, run a → cycle panel drawn, no tasks.
  await setExpr('a', 'b+1');
  await click(`[data-id="a"] button.primary`);
  await waitFor(`document.querySelector('[data-testid="cycle-path"]') !== null`, 'cycle panel');
  const cycle = await evaluate(`[...document.querySelectorAll('[data-testid="cycle-path"] .node')].map(n => n.textContent)`);
  assert.deepEqual(cycle, ['a', 'b', 'a'], 'cycle drawn a→b→a');
  const released = await evaluate(`[...document.querySelectorAll('[data-testid^="release:"]')].map(b => b.disabled)`);
  assert.ok(released.every(Boolean), 'no release bucket has work after a cycle');

  // 7. Save / reload: expressions and history survive, nothing says running.
  await evaluate(`fetch('/api/cells/a', {method:'PATCH', headers:{'Content-Type':'application/json'}, body: JSON.stringify({expr:'2*3'})}).then(() => window.__notebook.refresh())`);
  await click('#saveBtn');
  await waitFor(`document.querySelector('#saveNote').textContent.includes('已保存')`, 'save note');
  await evaluate(`window.confirm = () => true`);
  await click(`#reloadBtn`);
  await waitFor(`document.querySelector('[data-testid="status:b"]')?.textContent !== '运行中'`, 'b not running after reload');
  // b's saved output may be stale/latest depending on the last edit; what
  // matters is that no fake running state and history came back.
  assert.ok(['最新','过期','失败','未运行'].includes(await badge('b')), 'b shows persisted state');
  assert.equal((await evaluate(`document.querySelectorAll('.cell .badge.running').length`)), 0, 'no running badge after reload');
  const histAfter = await evaluate(`[...document.querySelectorAll('[data-testid="history:b"] tbody tr')].length`);
  assert.ok(histAfter >= 1, 'history survives reload');

  // 8. Shared dependency cancel through the UI. Setup uses the JSON API
  // (the page has no bulk-import button); every action after setup uses the
  // real page buttons.
  // Remove all current cells, then re-seed. IDs from a deleted cell cannot be
  // reused (stable IDs are reserved), so use fresh IDs for this scenario.
  await evaluate(`fetch('/api/state').then(r => r.json()).then(async s => {
    for (const c of s.cells) await fetch('/api/cells/' + encodeURIComponent(c.id), {method:'DELETE'});
  })`);
  await evaluate(`window.__notebook.refresh()`);
  await evaluate(`fetch('/api/cells', {method:'POST', headers:{'Content-Type':'application/json'},
      body: JSON.stringify({id:'s1', expr:'1', delay:'0'})})
    .then(() => fetch('/api/cells', {method:'POST', headers:{'Content-Type':'application/json'},
      body: JSON.stringify({id:'s2', expr:'s1+1', delay:'250'})}))
    .then(() => fetch('/api/cells', {method:'POST', headers:{'Content-Type':'application/json'},
      body: JSON.stringify({id:'s3', expr:'s1+2', delay:'800'})}))
    .then(() => window.__notebook.refresh())`);
  await waitFor(`document.querySelector('.cell[data-id="s3"]')`, 'shared setup visible');
  await click(`[data-id="s2"] button.primary`);
  await click(`[data-id="s3"] button.primary`);
  await click(`[data-id="s2"] button.danger`);
  await evaluate(`fetch('/api/state').then(r => r.json()).then(s => {
    const a = s.tasks.filter(t => t.cellId === 's1');
    window.__sharedA = a.map(t => ({state: t.state, users: t.userRuns}));
  })`);
  const shared = await evaluate(`window.__sharedA`);
  assert.ok(shared.some(t => t.state !== 'cancelled'), 'shared a still alive after b cancels: ' + JSON.stringify(shared));
  await click(`[data-testid="release:0"]`);
  await click(`[data-id="s3"] button.danger`);
  const shared2 = await evaluate(`fetch('/api/state').then(r => r.json()).then(s =>
    s.tasks.filter(t => t.cellId === 's1').map(t => t.state))`);
  assert.ok(shared2.every(x => x === 'cancelled'), 'a stopped after last user cancels');
  console.log('BROWSER_UI_DEMO_OK');
  cleanup(0);
}

main().catch((e) => { console.error('browser-demo failed:', e.message); cleanup(1); });
