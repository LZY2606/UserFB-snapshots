// scripts/cdp-smoke.mjs — zero-dependency real-browser smoke test.
//
// Drives an installed Chromium-family browser (Google Chrome by default; set
// CHROME_PATH) over the DevTools pipe (--remote-debugging-pipe, no TCP port),
// loads the REAL web/app.js + web/core.js from ../web, and intercepts the
// /api/** requests with a faithful in-process mock of the Go engine. This is
// useful in sandboxes where localhost binding is disabled; the authoritative
// server checks are test/checks.mjs (real Go server) and `go test ./...`.
//
// Run: node scripts/cdp-smoke.mjs
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const WEB = path.join(ROOT, 'web');
const TMP = process.env.TMPDIR || os.tmpdir();

const CHROME_CANDIDATES = [
  process.env.CHROME_PATH,
  '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
  '/Applications/Chromium.app/Contents/MacOS/Chromium',
  '/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge',
  '/usr/bin/chromium',
  '/usr/bin/chromium-browser',
].filter(Boolean);
const CHROME = CHROME_CANDIDATES.find((p) => fs.existsSync(p));
if (!CHROME) {
  console.log('cdp-smoke: no Chromium-family browser found; skipping (set CHROME_PATH).');
  process.exit(0);
}

const profile = path.join(TMP, 'hexedit-cdp-chrome-profile');
fs.rmSync(profile, { recursive: true, force: true });
fs.mkdirSync(profile, { recursive: true });
fs.mkdirSync(path.join(TMP, 'hexedit-chrome-crash'), { recursive: true });
fs.writeFileSync(path.join(TMP, 'hexedit-case12.bin'), Buffer.from('12', 'hex'));
fs.writeFileSync(path.join(TMP, 'hexedit-recovery.bin'), Buffer.from('00112233', 'hex'));
const CASE12 = path.join(TMP, 'hexedit-case12.bin');
const RECOVERY = path.join(TMP, 'hexedit-recovery.bin');

const sample20 = () => Buffer.from([0x00, 0x7f, 0x80, 0xff, 0x46, 0x49, 0x52, 0x4d, 0x57, 0x41, 0x52, 0x45, 0x2d, 0x56, 0x31, 0x2e, 0x30, 0x2e, 0x30, 0x0a]);

const mock = { bytes: sample20(), name: 'firmware-sample.bin', undo: [], byteCalls: 0, lastByte: null };
function dto() {
  return { id: 'mock1', name: mock.name, size: mock.bytes.length, rowWidth: 16, undoDepth: mock.undo.length, createdAt: new Date().toISOString() };
}
function resetStore(bytes, name) { mock.bytes = Buffer.from(bytes); mock.name = name; mock.undo = []; }
function rowsPayload(start, count) {
  const totalRows = Math.ceil(mock.bytes.length / 16);
  start = Math.max(0, start | 0);
  count = Math.min(256, count | 0 || 32);
  const end = Math.min(totalRows, start + count);
  const rows = [];
  for (let i = start; i < end; i++) {
    const off = i * 16;
    rows.push({ index: i, offset: off, bytes: [...mock.bytes.subarray(off, Math.min(off + 16, mock.bytes.length))] });
  }
  return { size: mock.bytes.length, rowWidth: 16, totalRows, start, count: rows.length, rows };
}
function mockApi(method, urlPath, q, postData) {
  const j = (obj, status = 200) => ({ status, body: Buffer.from(JSON.stringify(obj)), ct: 'application/json; charset=utf-8' });
  if (urlPath === '/api/health') return j({ ok: true, service: 'mock', maxFileSize: 16777216, rowWidth: 16, dataDir: TMP });
  if (urlPath === '/api/sessions/sample' && method === 'POST') {
    const kind = JSON.parse(postData || '{}').kind || 'firmware';
    if (kind === 'large') resetStore(Buffer.alloc(16 * 1024 * 1024, 0x55), 'firmware-16mib-pattern.bin');
    else resetStore(sample20(), 'firmware-sample.bin');
    return j(dto(), 201);
  }
  if (urlPath === '/api/sessions' && method === 'POST') {
    const name = q.get('name') || 'firmware.bin';
    if (name.includes('case12')) resetStore(Buffer.from([0x12]), name);
    else if (name.includes('recovery')) resetStore(Buffer.from([0x00, 0x11, 0x22, 0x33]), name);
    else resetStore(Buffer.from(postData || ''), name);
    return j(dto(), 201);
  }
  const rm = urlPath.match(/^\/api\/sessions\/[^/]+\/(rows|undo|byte|delete|download)$/);
  if (urlPath === '/api/sessions/mock1' && method === 'GET') return j(dto());
  if (rm) {
    const action = rm[1];
    if (action === 'rows' && method === 'GET') return j(rowsPayload(Number(q.get('start') || 0), Number(q.get('count') || 32)));
    if (action === 'undo' && method === 'GET') return j({ depth: mock.undo.length });
    if (action === 'download' && method === 'GET') return { status: 200, body: mock.bytes, ct: 'application/octet-stream', disposition: `attachment; filename="${mock.name}"` };
    const body = JSON.parse(postData || '{}');
    if (action === 'byte' && method === 'POST') {
      mock.byteCalls++; mock.lastByte = body;
      const { offset, value, mode = 'overwrite', selBefore = { start: offset, end: offset } } = body;
      let op;
      if (mode === 'insert') {
        mock.bytes = Buffer.concat([mock.bytes.subarray(0, offset), Buffer.from([value]), mock.bytes.subarray(offset)]);
        op = { kind: 'byte', mode, offset, newByte: value, selBefore, selAfter: { start: offset + 1, end: offset + 1 } };
      } else if (offset < mock.bytes.length) {
        const oldByte = mock.bytes[offset];
        mock.bytes[offset] = value;
        op = { kind: 'byte', mode, offset, oldByte, newByte: value, selBefore, selAfter: { start: offset + 1, end: offset + 1 } };
      } else {
        mock.bytes = Buffer.concat([mock.bytes, Buffer.from([value])]);
        op = { kind: 'byte', mode, offset, appended: true, newByte: value, selBefore, selAfter: { start: offset + 1, end: offset + 1 } };
      }
      mock.undo.push(op);
      return j({ size: mock.bytes.length, op });
    }
    if (action === 'delete' && method === 'POST') {
      const { start, end, selBefore } = body;
      const removed = Buffer.from(mock.bytes.subarray(start, end));
      mock.bytes = Buffer.concat([mock.bytes.subarray(0, start), mock.bytes.subarray(end)]);
      const op = { kind: 'delete', offset: start, removed: [...removed], selBefore: selBefore || { start, end }, selAfter: { start, end: start } };
      mock.undo.push(op);
      return j({ size: mock.bytes.length, op });
    }
    if (action === 'undo' && method === 'POST') {
      const op = mock.undo.pop() || null;
      if (op) {
        if (op.kind === 'byte') {
          if (op.mode === 'overwrite' && op.appended) mock.bytes = mock.bytes.subarray(0, op.offset);
          else if (op.mode === 'overwrite') mock.bytes[op.offset] = op.oldByte;
          else mock.bytes = Buffer.concat([mock.bytes.subarray(0, op.offset), mock.bytes.subarray(op.offset + 1)]);
        } else {
          const chunk = Buffer.from(op.removed);
          mock.bytes = Buffer.concat([mock.bytes.subarray(0, op.offset), chunk, mock.bytes.subarray(op.offset)]);
        }
      }
      return j({ size: mock.bytes.length, op });
    }
  }
  return j({ error: 'mock route not found: ' + method + ' ' + urlPath }, 404);
}

// ---- minimal CDP-over-pipe client ----
const proc = spawn(CHROME, [
  '--headless=new', '--no-sandbox', '--disable-gpu', '--disable-dev-shm-usage',
  '--disable-background-networking', '--disable-sync', '--disable-component-update',
  '--disable-domain-reliability', '--disable-crash-reporter', '--disable-breakpad',
  '--no-first-run', '--no-default-browser-check',
  `--user-data-dir=${profile}`,
  `--crash-dumps-dir=${path.join(TMP, 'hexedit-chrome-crash')}`,
  '--remote-debugging-pipe', '--window-size=1440,900', 'about:blank',
], { stdio: ['ignore', 'pipe', 'pipe', 'pipe', 'pipe'] });
proc.on('exit', (c) => console.log('[chrome exited', c, ']'));

let frameBuf = Buffer.alloc(0);
const pending = new Map();
const handlers = new Map();
let msgId = 0;
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

proc.stdio[4].on('data', (chunk) => {
  frameBuf = Buffer.concat([frameBuf, chunk]);
  let idx;
  while ((idx = frameBuf.indexOf(0)) >= 0) {
    const frame = frameBuf.subarray(0, idx).toString('utf8');
    frameBuf = frameBuf.subarray(idx + 1);
    if (!frame) continue;
    let msg;
    try { msg = JSON.parse(frame); } catch { continue; }
    if (msg.id && pending.has(msg.id)) {
      const p = pending.get(msg.id); pending.delete(msg.id);
      msg.error ? p.reject(new Error(JSON.stringify(msg.error))) : p.resolve(msg.result);
    } else if (msg.method) {
      for (const h of handlers.get(msg.method) || []) { try { h(msg.params); } catch (e) { console.error('handler', msg.method, e); } }
    }
  }
});
proc.stdio[3].on('error', (e) => console.error('stdio3 error', e));

function send(method, params = {}, sessionId) {
  const id = ++msgId;
  const payload = { id, method, params };
  if (sessionId) payload.sessionId = sessionId;
  return new Promise((resolve, reject) => {
    pending.set(id, { resolve, reject });
    proc.stdio[3].write(JSON.stringify(payload) + '\0', (err) => { if (err) { pending.delete(id); reject(err); } });
    setTimeout(() => { if (pending.has(id)) { pending.delete(id); reject(new Error('CDP timeout: ' + method)); } }, 20000);
  });
}
function on(method, fn) { if (!handlers.has(method)) handlers.set(method, new Set()); handlers.get(method).add(fn); }

let sessionId = null;
const S = (method, params) => send(method, params, sessionId);
const pageErrors = [];
on('Runtime.exceptionThrown', (p) => pageErrors.push('exception: ' + (p.exceptionDetails?.exception?.description || p.exceptionDetails?.text)));
on('Runtime.consoleAPICalled', (p) => { if (p.type === 'error') pageErrors.push('console.error: ' + p.args.map((a) => a.value || a.description || '').join(' ')); });

on('Fetch.requestPaused', async (p) => {
  try {
    const u = new URL(p.request.url);
    const staticMap = { '/': 'index.html', '/index.html': 'index.html', '/app.js': 'app.js', '/core.js': 'core.js', '/styles.css': 'styles.css' };
    let resp;
    if (staticMap[u.pathname]) {
      const file = path.join(WEB, staticMap[u.pathname]);
      const ext = path.extname(file);
      const ct = { '.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8', '.css': 'text/css; charset=utf-8' }[ext] || 'application/octet-stream';
      resp = { status: 200, body: fs.readFileSync(file), ct };
    } else {
      resp = mockApi(p.request.method, u.pathname, u.searchParams, p.request.postData || '');
    }
    const headers = [
      { name: 'Content-Type', value: resp.ct },
      { name: 'Content-Security-Policy', value: "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; connect-src 'self'; base-uri 'none'; frame-ancestors 'none'" },
    ];
    if (resp.disposition) headers.push({ name: 'Content-Disposition', value: resp.disposition });
    await S('Fetch.fulfillRequest', { requestId: p.requestId, responseCode: resp.status || 200, responseHeaders: headers, body: resp.body.toString('base64') });
  } catch (e) {
    console.error('route failure for', p.request.url, e);
    try { await S('Fetch.failRequest', { requestId: p.requestId, errorReason: 'Failed' }); } catch { /* ignore */ }
  }
});

let failures = 0;
function check(cond, msg) { if (cond) console.log('  ✓', msg); else { failures++; console.error('  ✗ FAIL:', msg); } }
async function ev(expr) {
  const r = await S('Runtime.evaluate', { expression: expr, returnByValue: true, awaitPromise: true });
  if (r.exceptionDetails) throw new Error('eval: ' + (r.exceptionDetails.exception?.description || r.exceptionDetails.text));
  return r.result.value;
}
async function waitFor(expr, timeout = 10000) {
  const deadline = Date.now() + timeout;
  let last;
  while (Date.now() < deadline) { last = await ev(expr); if (last) return last; await sleep(80); }
  throw new Error('waitFor timeout: ' + expr + ' last=' + JSON.stringify(last));
}
async function rectOf(sel) {
  return ev(`(()=>{const el=document.querySelector(${JSON.stringify(sel)});if(!el)return null;const r=el.getBoundingClientRect();return{x:r.x+r.width/2,y:r.y+r.height/2};})()`);
}
async function click(sel, mods = 0) {
  const rc = await rectOf(sel);
  if (!rc) throw new Error('click target missing: ' + sel);
  await S('Input.dispatchMouseEvent', { type: 'mouseMoved', x: rc.x, y: rc.y });
  await S('Input.dispatchMouseEvent', { type: 'mousePressed', x: rc.x, y: rc.y, button: 'left', buttons: 1, clickCount: 1, modifiers: mods });
  await S('Input.dispatchMouseEvent', { type: 'mouseReleased', x: rc.x, y: rc.y, button: 'left', buttons: 0, clickCount: 1, modifiers: mods });
  await sleep(80);
}
async function key(k) {
  const base = { key: k.key, code: k.code, windowsVirtualKeyCode: k.vk, nativeVirtualKeyCode: k.vk, modifiers: k.mods || 0 };
  await S('Input.dispatchKeyEvent', { type: 'keyDown', ...base });
  await S('Input.dispatchKeyEvent', { type: 'keyUp', ...base });
  await sleep(70);
}
async function setInputFile(selector, file) {
  const doc = await S('DOM.getDocument', { depth: 0 });
  const q = await S('DOM.querySelector', { nodeId: doc.root.nodeId, selector });
  await S('DOM.setFileInputFiles', { files: [file], nodeId: q.nodeId });
  await sleep(150);
}

try {
  await sleep(1500);
  const ver = await send('Browser.getVersion');
  console.log('Chrome CDP:', ver.product);
  const created = await send('Target.createTarget', { url: 'about:blank' });
  const attached = await send('Target.attachToTarget', { targetId: created.targetId, flatten: true });
  sessionId = attached.sessionId;
  await S('Page.enable'); await S('Runtime.enable'); await S('DOM.enable');
  await S('Fetch.enable', { patterns: [{ urlPattern: '*hexedit.test*', requestStage: 'Request' }] });

  await S('Page.navigate', { url: 'http://hexedit.test/' });
  await waitFor(`document.readyState==='complete' && !!document.getElementById('btn-sample')`);
  console.log('page loaded; title =', await ev('document.title'));

  console.log('\n[1] sample dual views');
  await click('#btn-sample');
  await waitFor(`window.__HEX_TRAINER__?.session?.size===20`);
  await waitFor(`document.querySelectorAll('#hex-rows .hex-row').length>0`);
  await sleep(300);
  const sv = await ev(`(()=>({
    hex0: document.querySelector('#hex-rows .hex-row[data-row="0"]').textContent.replace(/\\s+/g,' ').trim(),
    ascii0: document.querySelector('#ascii-rows .ascii-row[data-row="0"]').textContent.replace(/\\s+/g,''),
    ascii1: document.querySelector('#ascii-rows .ascii-row[data-row="1"]').textContent.replace(/\\s+/g,''),
    hexDom: window.__HEX_TRAINER__.hexRowDomCount(),
  }))()`);
  check(['00', '7F', '80', 'FF'].every((h) => sv.hex0.includes(h)), 'hex row0 contains 00 7F 80 FF :: ' + sv.hex0);
  check(sv.ascii0.includes('....FIRMWARE-V1.'), 'ascii row0 dots + FIRMWARE-V1. :: ' + sv.ascii0);
  check(sv.ascii1 === '0.0.', 'incomplete last row ascii = 0.0. :: ' + sv.ascii1);
  check(sv.hexDom <= 4, 'only 2 logical rows -> ' + sv.hexDom + ' hex DOM rows');

  console.log('\n[2] ASCII dot click');
  await click('#ascii-rows .char-cell[data-offset="0"].nonprint');
  check(await ev('window.__HEX_TRAINER__.state.focus') === 0, 'dot click focuses offset 0');

  console.log('\n[3] normal nibble transaction');
  await click('#hex-rows .byte-cell[data-offset="0"]');
  await key({ key: 'a', code: 'KeyA', vk: 65 });
  const pv = await ev(`(()=>({ pending: window.__HEX_TRAINER__.state.pending, preview: document.querySelector('#hex-rows .nib.preview')?.textContent }))()`);
  check(pv.pending && pv.pending.high === 0xA && pv.preview === 'A', 'first digit A -> preview only :: ' + JSON.stringify(pv));
  check(mock.byteCalls === 0, 'no /byte request after first nibble (calls=' + mock.byteCalls + ')');
  await key({ key: 'ArrowRight', code: 'ArrowRight', vk: 39 });
  const afterMove = await ev(`({p: window.__HEX_TRAINER__.state.pending, f: window.__HEX_TRAINER__.state.focus})`);
  check(afterMove.p === null && afterMove.f === 1, 'ArrowRight cancels pending and moves to 1 :: ' + JSON.stringify(afterMove));
  check(mock.byteCalls === 0, 'cancel by move commits nothing');

  await click('#hex-rows .byte-cell[data-offset="0"]');
  await key({ key: '5', code: 'Digit5', vk: 53 });
  check((await ev('window.__HEX_TRAINER__.state.pending?.high')) === 5, 'preview 5 armed');
  await click('#layout-ascii');
  check(await ev('window.__HEX_TRAINER__.state.pending') === null, 'view layout switch cancels pending');
  await click('#layout-dual');
  await sleep(150);

  await click('#hex-rows .byte-cell[data-offset="2"]');
  await key({ key: 'c', code: 'KeyC', vk: 67 });
  check((await ev('window.__HEX_TRAINER__.state.pending?.high')) === 0xC, 'preview C armed at offset2');
  await click('#mode-insert');
  check(await ev('window.__HEX_TRAINER__.state.pending') === null, 'mode switch cancels pending');
  await click('#mode-overwrite');

  console.log('\n[4] counterexample 12 + AB + undo');
  await setInputFile('#file-input', CASE12);
  await waitFor(`window.__HEX_TRAINER__?.session?.size===1`);
  await sleep(200);
  await click('#hex-rows .byte-cell[data-offset="1"].row-tail');
  await key({ key: 'a', code: 'KeyA', vk: 65 });
  await key({ key: 'b', code: 'KeyB', vk: 66 });
  await waitFor(`window.__HEX_TRAINER__?.state?.size===2`);
  await waitFor(`document.querySelector('#hex-rows .byte-cell[data-offset="1"]')?.textContent==='AB'`);
  await sleep(200);
  check(mock.byteCalls === 1 && mock.lastByte.offset === 1 && mock.lastByte.value === 0xAB && mock.lastByte.mode === 'overwrite',
    'exactly one byte commit off=1 val=AB overwrite (EOF append) :: ' + JSON.stringify(mock.lastByte));
  check(mock.bytes.toString('hex') === '12ab', 'mock Go copy = 12ab');
  check((await ev('window.__HEX_TRAINER__.state.undoDepth')) === 1, 'undo depth 1');
  await key({ key: 'z', code: 'KeyZ', vk: 90, mods: 2 });
  await waitFor(`window.__HEX_TRAINER__?.state?.size===1`);
  await waitFor(`document.querySelector('#hex-rows .byte-cell[data-offset="0"]')?.textContent==='12'`);
  await sleep(200);
  const undo12 = await ev(`({sel: window.__HEX_TRAINER__.state.selection(), depth: window.__HEX_TRAINER__.state.undoDepth})`);
  check(undo12.sel.start === 1 && undo12.sel.end === 1 && undo12.depth === 0, 'undo restores 12 + selection {1,1} :: ' + JSON.stringify(undo12));
  check(mock.bytes.toString('hex') === '12', 'mock Go copy restored to 12');

  console.log('\n[5] recovery delete [1,3) + undo');
  await setInputFile('#file-input', RECOVERY);
  await waitFor(`window.__HEX_TRAINER__?.session?.size===4`);
  await sleep(200);
  await click('#hex-rows .byte-cell[data-offset="1"]');
  await click('#hex-rows .byte-cell[data-offset="3"]', 8);
  const range = await ev('window.__HEX_TRAINER__.state.selection()');
  check(range.start === 1 && range.end === 3, 'shift-click selection [1,3) :: ' + JSON.stringify(range));
  await click('#btn-delete');
  await waitFor(`window.__HEX_TRAINER__?.state?.size===2`);
  await sleep(300);
  const delView = await ev(`(()=>({ sel: window.__HEX_TRAINER__.state.selection(), hex0: document.querySelector('#hex-rows .hex-row[data-row="0"]').textContent.replace(/\\s+/g,''), ascii0: document.querySelector('#ascii-rows .ascii-row[data-row="0"]').textContent.replace(/\\s+/g,'') }))()`);
  check(delView.sel.start === 1 && delView.sel.end === 1, 'delete collapses selection to 1 :: ' + JSON.stringify(delView.sel));
  check(delView.hex0.startsWith('0033'), 'hex view 0033 :: ' + delView.hex0);
  check(delView.ascii0 === '.3', 'ascii view .3 :: ' + delView.ascii0);
  check(mock.bytes.toString('hex') === '0033', 'saved bytes 0033');
  await click('#btn-undo');
  await waitFor(`window.__HEX_TRAINER__?.state?.size===4`);
  await sleep(300);
  const recSel = await ev('window.__HEX_TRAINER__.state.selection()');
  check(recSel.start === 1 && recSel.end === 3, 'undo restores selection [1,3) :: ' + JSON.stringify(recSel));
  check(mock.bytes.toString('hex') === '00112233', 'saved bytes restored 00112233');

  console.log('\n[6] insert mode');
  await click('#mode-insert');
  await click('#hex-rows .byte-cell[data-offset="0"]');
  await key({ key: '0', code: 'Digit0', vk: 48 });
  await key({ key: 'f', code: 'KeyF', vk: 70 });
  await waitFor(`window.__HEX_TRAINER__?.state?.size===5`);
  await sleep(200);
  check(mock.lastByte.mode === 'insert' && mock.lastByte.value === 0x0f && mock.lastByte.offset === 0, 'insert commit 0F at 0 :: ' + JSON.stringify(mock.lastByte));
  check(mock.bytes.toString('hex') === '0f00112233', 'inserted bytes :: ' + mock.bytes.toString('hex'));
  await click('#btn-undo');
  await waitFor(`window.__HEX_TRAINER__?.state?.size===4`);
  check(mock.bytes.toString('hex') === '00112233', 'insert undo restores');
  await click('#mode-overwrite');

  console.log('\n[7] 16 MiB virtualization');
  await click('#btn-large');
  await waitFor(`window.__HEX_TRAINER__?.session?.size===16777216`, 30000);
  await waitFor(`document.querySelectorAll('#hex-rows .hex-row').length>0`, 15000);
  await sleep(600);
  const stats = await ev(`({ h: window.__HEX_TRAINER__.hexRowDomCount(), a: window.__HEX_TRAINER__.asciiRowDomCount(), spacer: document.getElementById('hex-spacer').style.height })`);
  check(stats.h <= 80 && stats.a <= 80, `DOM rows bounded (hex=${stats.h}, ascii=${stats.a}) spacer=${stats.spacer}`);
  await ev(`(()=>{const s=document.getElementById('hex-scroll');s.scrollTop=s.scrollHeight;s.dispatchEvent(new Event('scroll'));})()`);
  await sleep(700);
  const lastRow = await ev(`document.querySelector('#hex-rows .hex-row:last-child')?.getAttribute('data-row')`);
  check(Number(lastRow) >= 1048570, 'bottom renders final row index ' + lastRow);

  await sleep(300);
  check(pageErrors.length === 0, 'no page errors: ' + pageErrors.join(' | '));
  console.log('\n' + (failures === 0 ? 'CDP_SMOKE_ALL_OK' : `CDP_SMOKE_FAILURES=${failures}`));
} catch (e) {
  console.error('CDP SMOKE FATAL:', e);
  failures++;
} finally {
  try { proc.kill('SIGTERM'); } catch { /* ignore */ }
  setTimeout(() => process.exit(failures === 0 ? 0 : 1), 300);
}
