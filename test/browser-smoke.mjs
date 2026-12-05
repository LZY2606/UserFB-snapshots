// browser-smoke.mjs — launches a real Chrome/Chromium (headless) against a tiny local static
// server rooted at the repository, loads test/browser/smoke.html (which imports the real
// QuantityInput component) and collects the in-page assertions. No npm dependencies: uses
// Node's built-in http/fs/child_process and the global WebSocket (Node >= 22).
//
// Run:  node test/browser-smoke.mjs
// Optional: CHROME_BIN=/path/to/Chrome node test/browser-smoke.mjs
//
// Note: this script needs to bind 127.0.0.1 and spawn Chrome (which needs a Unix singleton
// socket); sandboxed/locked-down CI environments may block those — in that case follow the
// manual browser steps in README.md instead.

import http from 'node:http';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawn } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const REPO_ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const SMOKE_URL_PATH = '/test/browser/smoke.html';

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
};

function startStaticServer() {
  const server = http.createServer((req, res) => {
    try {
      const urlPath = decodeURIComponent(new URL(req.url, 'http://127.0.0.1').pathname);
      const relative = urlPath === '/' ? '/test/browser/smoke.html' : urlPath;
      const file = path.normalize(path.join(REPO_ROOT, relative));
      if (!file.startsWith(REPO_ROOT) || !fs.existsSync(file) || !fs.statSync(file).isFile()) {
        res.writeHead(404); res.end('not found'); return;
      }
      res.writeHead(200, { 'Content-Type': MIME[path.extname(file)] || 'application/octet-stream' });
      fs.createReadStream(file).pipe(res);
    } catch (err) {
      res.writeHead(500); res.end(String(err));
    }
  });
  return new Promise((resolve, reject) => {
    server.on('error', reject);
    server.listen(0, '127.0.0.1', () => resolve(server));
  });
}

function findChrome() {
  if (process.env.CHROME_BIN && fs.existsSync(process.env.CHROME_BIN)) return process.env.CHROME_BIN;
  const candidates = [
    '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
    '/Applications/Chromium.app/Contents/MacOS/Chromium',
    '/usr/bin/google-chrome',
    '/usr/bin/google-chrome-stable',
    '/usr/bin/chromium',
    '/usr/bin/chromium-browser',
    'google-chrome',
    'chromium',
  ];
  for (const candidate of candidates) {
    if (candidate.includes('/') ? fs.existsSync(candidate) : true) return candidate;
  }
  return 'google-chrome';
}

function sleep(ms) {
  return new Promise((r) => setTimeout(r, ms));
}

async function waitForDevToolsPort(profileDir, timeoutMs = 20000) {
  const file = path.join(profileDir, 'DevToolsActivePort');
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    try {
      const [port, wsPath] = fs.readFileSync(file, 'utf8').trim().split('\n');
      if (port) return { port: Number(port), wsPath };
    } catch { /* Chrome still starting */ }
    await sleep(250);
  }
  throw new Error('Timed out waiting for Chrome DevToolsActivePort');
}

async function cdpConnect(wsUrl) {
  const ws = new WebSocket(wsUrl);
  await new Promise((resolve, reject) => {
    ws.addEventListener('open', resolve, { once: true });
    ws.addEventListener('error', () => reject(new Error('CDP WebSocket error')), { once: true });
  });
  let nextId = 1;
  const pending = new Map();
  const events = [];
  ws.addEventListener('message', (event) => {
    const msg = JSON.parse(typeof event.data === 'string' ? event.data : event.data.toString());
    if (msg.id && pending.has(msg.id)) {
      const { resolve, reject } = pending.get(msg.id);
      pending.delete(msg.id);
      if (msg.error) reject(new Error(`CDP ${msg.method || ''}: ${msg.error.message}`));
      else resolve(msg.result);
    } else if (msg.method) {
      events.push(msg);
    }
  });
  function send(method, params = {}) {
    const id = nextId++;
    return new Promise((resolve, reject) => {
      pending.set(id, { resolve, reject });
      ws.send(JSON.stringify({ id, method, params }));
    });
  }
  return { ws, send, events, close: () => ws.close() };
}

async function main() {
  const server = await startStaticServer();
  const port = server.address().port;
  const pageUrl = `http://127.0.0.1:${port}${SMOKE_URL_PATH}`;
  const profileDir = fs.mkdtempSync(path.join(os.tmpdir(), 'qi-browser-smoke-'));
  const chromeBin = findChrome();
  console.log(`[browser-smoke] chrome: ${chromeBin}`);
  console.log(`[browser-smoke] page:   ${pageUrl}`);

  const chrome = spawn(chromeBin, [
    '--headless=new',
    '--no-sandbox',
    '--disable-gpu',
    '--disable-dev-shm-usage',
    '--no-first-run',
    '--no-default-browser-check',
    '--disable-crash-reporter',
    '--disable-breakpad',
    `--user-data-dir=${profileDir}`,
    '--remote-debugging-port=0',
    pageUrl,
  ], { stdio: ['ignore', 'pipe', 'pipe'] });
  let chromeStderr = '';
  chrome.stderr.on('data', (chunk) => { chromeStderr += chunk.toString(); });
  chrome.on('exit', (code) => { if (code !== 0 && code !== null) console.log(`[browser-smoke] chrome exited code=${code}`); });

  let cdp;
  try {
    const { port: devtoolsPort } = await waitForDevToolsPort(profileDir);
    const targets = await (await fetch(`http://127.0.0.1:${devtoolsPort}/json`)).json();
    const pageTarget = targets.find((t) => t.type === 'page' && t.url.includes('smoke.html'))
      || targets.find((t) => t.type === 'page');
    if (!pageTarget?.webSocketDebuggerUrl) throw new Error('No page target with DevTools WebSocket');

    cdp = await cdpConnect(pageTarget.webSocketDebuggerUrl);
    await cdp.send('Runtime.enable');
    await cdp.send('Page.enable');
    await cdp.send('Log.enable');

    let summary = null;
    const deadline = Date.now() + 45000;
    while (Date.now() < deadline && !summary) {
      const evaluated = await cdp.send('Runtime.evaluate', {
        expression: 'window.__SMOKE_RESULT__',
        returnByValue: true,
      });
      summary = evaluated.result?.value ?? null;
      if (!summary) await sleep(500);
    }

    const exceptions = cdp.events
      .filter((e) => e.method === 'Runtime.exceptionThrown')
      .map((e) => e.params?.exceptionDetails?.text || JSON.stringify(e.params));
    const consoleErrors = cdp.events
      .filter((e) => e.method === 'Runtime.consoleAPICalled' && e.params?.type === 'error')
      .map((e) => e.params.args?.map((a) => a.value || a.description || '').join(' '));

    if (!summary) {
      console.log(chromeStderr.split('\n').filter((l) => /ERROR|Error|exception/i.test(l)).slice(-15).join('\n'));
      throw new Error('Timed out waiting for window.__SMOKE_RESULT__ (page may have failed to load)');
    }

    for (const r of summary.results) console.log(`${r.ok ? 'PASS' : 'FAIL'}  ${r.msg}`);
    if (exceptions.length) console.log('PAGE_EXCEPTIONS:\n' + exceptions.join('\n'));
    if (consoleErrors.length) console.log('CONSOLE_ERRORS:\n' + consoleErrors.join('\n'));

    const ok = summary.failures === 0 && exceptions.length === 0;
    console.log(`BROWSER_SMOKE_${ok ? 'OK' : 'FAIL'} total=${summary.total} failures=${summary.failures}`
      + (exceptions.length ? ` exceptions=${exceptions.length}` : ''));
    process.exitCode = ok ? 0 : 1;
  } catch (err) {
    console.error('BROWSER_SMOKE_ERROR:', err.message);
    if (chromeStderr) console.error(chromeStderr.split('\n').slice(-20).join('\n'));
    process.exitCode = 1;
  } finally {
    try { cdp?.close(); } catch { /* noop */ }
    try { chrome.kill('SIGTERM'); } catch { /* noop */ }
    server.close();
    try { fs.rmSync(profileDir, { recursive: true, force: true }); } catch { /* noop */ }
  }
}

main();
