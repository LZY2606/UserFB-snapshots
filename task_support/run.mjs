import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {spawn} from 'node:child_process';
import {serve} from './server.mjs';
const target = process.argv[2];
if (!target || path.isAbsolute(target) || target.split('/').includes('..') || !fs.statSync(target).isFile()) throw Error('test module required');
const root = process.cwd();
const profile = fs.mkdtempSync(path.join(os.tmpdir(), 'component-check-'));
const {server, origin} = await serve(root);
const chrome = process.env.CHROME_BIN || (process.platform === 'darwin' ? '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome' : 'chromium');
const child = spawn(chrome, ['--headless=new', '--no-sandbox', '--disable-gpu', '--remote-debugging-port=0', '--user-data-dir=' + profile, 'about:blank'], {stdio: 'ignore'});
let socket;
const timeout = setTimeout(() => { console.error('browser check timed out'); child.kill('SIGKILL'); process.exit(1); }, 45000);
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
try {
  let port;
  for (let i = 0; i < 100; i++) {
    try { port = Number(fs.readFileSync(path.join(profile, 'DevToolsActivePort'), 'utf8').split('\n')[0]); break; } catch { await sleep(50); }
  }
  if (!port) throw Error('Chrome debugging endpoint unavailable');
  const pages = await (await fetch('http://127.0.0.1:' + port + '/json')).json();
  socket = new WebSocket(pages.find(page => page.type === 'page').webSocketDebuggerUrl);
  await new Promise((resolve, reject) => {socket.onopen = resolve; socket.onerror = reject;});
  let seq = 0;
  const pending = new Map();
  socket.onmessage = ({data}) => { const r = JSON.parse(data); if (pending.has(r.id)) { const [resolve, reject] = pending.get(r.id); pending.delete(r.id); r.error ? reject(Error(JSON.stringify(r.error))) : resolve(r.result); } };
  const send = (method, params = {}) => new Promise((resolve, reject) => { const id = ++seq; pending.set(id, [resolve, reject]); socket.send(JSON.stringify({id, method, params})); });
  await send('Page.navigate', {url: origin + '/task_support/harness.html'});
  for (let i = 0; i < 100; i++) { const r = await send('Runtime.evaluate', {expression: 'typeof window.runChecks'}); if (r.result.value === 'function') break; await sleep(30); }
  const groups = target === 'task_support/baseline.browser.mjs' ? ['baseline'] : ['selection', 'scroll', 'drag', 'interrupt'];
  const r = await send('Runtime.evaluate', {expression: 'window.runChecks(' + JSON.stringify(target) + ',' + JSON.stringify(groups) + ')', awaitPromise: true, returnByValue: true});
  if (r.exceptionDetails) throw Error(r.exceptionDetails.exception?.description || r.exceptionDetails.text);
  console.log(target === 'task_support/baseline.browser.mjs' ? 'SORTABLE_BASELINE_OK' : 'TOUCH_INTENT_CHECKS_OK', JSON.stringify(r.result.value));
} finally {
  clearTimeout(timeout); socket?.close(); server.close(); child.kill('SIGKILL');
  await new Promise(resolve => child.exitCode !== null || child.signalCode !== null ? resolve() : child.once('exit', resolve));
  fs.rmSync(profile, {recursive: true, force: true});
}
