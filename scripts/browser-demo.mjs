#!/usr/bin/env node
// scripts/browser-demo.mjs — 真实浏览器端到端演示（零第三方依赖，仅用 Node 内置能力 + CDP）。
//
// 用法：
//   node scripts/browser-demo.mjs                 # 自动 go build、启动 Go 服务、拉起系统 Chrome
//   BASE_URL=http://127.0.0.1:8080 node scripts/browser-demo.mjs   # 使用已在运行的服务
//   CHROME_BIN=/path/to/Chrome node scripts/browser-demo.mjs
//   HEADFUL=1 node scripts/browser-demo.mjs       # 显示 Chrome 窗口（默认 headless）
//
// 它在真实 Chrome 中驱动本应用，覆盖：材料 normal/counterexample、跨 strong 的 Ctrl+K、
// 重音两种字形的完整字素映射、用户选区保持、结果点击滚动到真实 Range、
// display:none 动态段落、迟到 v1 不覆盖 v2 的竞态、正文编辑重建，并保存截图。
// 需要 Node >= 22（全局 WebSocket / fetch）与系统 Chrome/Chromium。

import { spawn, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const BASE_URL = process.env.BASE_URL || '';
const HEADFUL = process.env.HEADFUL === '1';
const CHROME_BIN = process.env.CHROME_BIN || findChrome();
const artifactDir = path.join(os.tmpdir(), 'manual-search-browser-demo');
fs.mkdirSync(artifactDir, { recursive: true });

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function findChrome() {
  if (process.platform === 'darwin') {
    const p = '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome';
    if (fs.existsSync(p)) return p;
  }
  const candidates = process.platform === 'win32'
    ? [
      'C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe',
      'C:\\Program Files (x86)\\Google\\Chrome\\Application\\chrome.exe',
    ]
    : ['/usr/bin/google-chrome', '/usr/bin/google-chrome-stable', '/usr/bin/chromium', '/usr/bin/chromium-browser',
      '/Applications/Chromium.app/Contents/MacOS/Chromium'];
  for (const c of candidates) if (fs.existsSync(c)) return c;
  return 'google-chrome';
}

function freePort() {
  return new Promise((resolve, reject) => {
    const srv = net.createServer();
    srv.listen(0, '127.0.0.1', () => {
      const port = srv.address().port;
      srv.close(() => resolve(port));
    });
    srv.on('error', reject);
  });
}

async function waitForHttp(url, timeoutMs = 30000) {
  const t0 = Date.now();
  while (Date.now() - t0 < timeoutMs) {
    try {
      const res = await fetch(url);
      if (res.ok) return true;
    } catch { /* 服务尚未起来 */ }
    await sleep(200);
  }
  throw new Error(`等待 ${url} 超时`);
}

// ---------------------------------------------------------------- 启动 Go 服务

let serverProc = null;
let serverUrl = BASE_URL;
if (!BASE_URL) {
  const port = await freePort();
  const binPath = path.join(artifactDir, 'manual-search-server');
  console.log('[demo] 构建 Go 服务…');
  const build = spawnSync('go', ['build', '-o', binPath, '.'], {
    cwd: repoRoot, encoding: 'utf8', timeout: 180000,
    env: { ...process.env, GOCACHE: process.env.GOCACHE || path.join(os.tmpdir(), 'manual-search-gocache') },
  });
  if (build.status !== 0) {
    console.error(build.stdout || ''); console.error(build.stderr || '');
    console.error('[demo] go build 失败（需要 Go 工具链）');
    process.exit(2);
  }
  serverUrl = `http://127.0.0.1:${port}`;
  serverProc = spawn(binPath, {
    cwd: repoRoot,
    env: { ...process.env, ADDR: `127.0.0.1:${port}` },
    stdio: ['ignore', 'pipe', 'pipe'],
  });
  serverProc.stdout.on('data', (d) => process.stdout.write('[go] ' + d));
  serverProc.stderr.on('data', (d) => process.stderr.write('[go] ' + d));
  await waitForHttp(`${serverUrl}/healthz`);
  console.log('[demo] Go 服务已启动:', serverUrl);
} else {
  await waitForHttp(`${BASE_URL.replace(/\/$/, '')}/healthz`, 10000).catch(() => {
    console.warn('[demo] 未探测到 /healthz，继续尝试使用 BASE_URL（若服务未启动请先 go run .）');
  });
  console.log('[demo] 使用外部服务:', serverUrl);
}

// ---------------------------------------------------------------- 启动 Chrome + CDP

const profileDir = path.join(artifactDir, 'chrome-profile');
fs.rmSync(profileDir, { recursive: true, force: true });
fs.mkdirSync(profileDir, { recursive: true });
const chromeArgs = [
  ...(HEADFUL ? [] : ['--headless=new']),
  '--disable-gpu',
  '--no-first-run',
  '--no-default-browser-check',
  '--disable-extensions',
  '--disable-background-networking',
  '--remote-debugging-port=0',
  `--user-data-dir=${profileDir}`,
  '--window-size=1440,1000',
  'about:blank',
];
console.log('[demo] 启动 Chrome:', CHROME_BIN, HEADFUL ? '(headed)' : '(headless)');
const chromeProc = spawn(CHROME_BIN, chromeArgs, { stdio: ['ignore', 'pipe', 'pipe'] });
chromeProc.stderr.on('data', () => { /* 静默 Chrome 噪声；失败时再看 */ });

// 任何退出路径都清理我们拉起的子进程。
const killChildren = () => {
  try { chromeProc.kill('SIGTERM'); } catch { /* already gone */ }
  try { serverProc?.kill('SIGTERM'); } catch { /* already gone */ }
};
process.on('exit', killChildren);
process.on('SIGINT', () => { killChildren(); process.exit(130); });
process.on('SIGTERM', () => { killChildren(); process.exit(143); });

async function readDevToolsPort() {
  const file = path.join(profileDir, 'DevToolsActivePort');
  const t0 = Date.now();
  while (Date.now() - t0 < 20000) {
    try {
      const txt = fs.readFileSync(file, 'utf8');
      const port = Number(txt.split('\n')[0].trim());
      if (port > 0) return port;
    } catch { /* 等待文件 */ }
    await sleep(150);
  }
  throw new Error('Chrome DevTools 端口文件未出现');
}
const cdpPort = await readDevToolsPort();
const cdpHttp = `http://127.0.0.1:${cdpPort}`;
await waitForHttp(`${cdpHttp}/json/version`, 10000);
const targets = await (await fetch(`${cdpHttp}/json/list`)).json();
const pageTarget = targets.find((t) => t.type === 'page' && t.webSocketDebuggerUrl) || targets[0];
if (!pageTarget?.webSocketDebuggerUrl) throw new Error('未找到 Chrome page target');

const ws = new WebSocket(pageTarget.webSocketDebuggerUrl);
await new Promise((resolve, reject) => {
  ws.addEventListener('open', resolve, { once: true });
  ws.addEventListener('error', reject, { once: true });
});

let msgId = 0;
const pending = new Map();
ws.addEventListener('message', (ev) => {
  const msg = JSON.parse(ev.data);
  if (msg.id && pending.has(msg.id)) {
    const { resolve, reject } = pending.get(msg.id);
    pending.delete(msg.id);
    if (msg.error) reject(new Error(`CDP ${msg.method || ''}: ${msg.error.message}`));
    else resolve(msg.result);
  }
});
function cdp(method, params = {}) {
  const id = ++msgId;
  return new Promise((resolve, reject) => {
    pending.set(id, { resolve, reject });
    ws.send(JSON.stringify({ id, method, params }));
  });
}
async function evalPage(expression) {
  const res = await cdp('Runtime.evaluate', {
    expression, awaitPromise: true, returnByValue: true, timeout: 60000,
  });
  if (res.exceptionDetails) {
    const ed = res.exceptionDetails;
    throw new Error('页面脚本异常: ' + (ed.exception?.description || ed.text));
  }
  return res.result?.value;
}

await cdp('Page.enable');
await cdp('Runtime.enable');
await cdp('Page.navigate', { url: `${serverUrl}/` });

// ---------------------------------------------------------------- 页面内场景

const scenario = String.raw`
(async () => {
  const lines = [];
  let failures = 0;
  const check = (name, cond, extra) => {
    lines.push((cond ? 'PASS' : 'FAIL') + ' | ' + name + (extra !== undefined ? ' | ' + String(extra) : ''));
    if (!cond) failures++;
  };
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
  const waitFor = async (fn, ms, label) => {
    const t0 = Date.now();
    while (Date.now() - t0 < ms) {
      try { const v = fn(); if (v) return v; } catch (e) {}
      await sleep(30);
    }
    throw new Error('wait timeout: ' + label);
  };
  const E_ACUTE = String.fromCharCode(0x00e9);
  const E_COMB = 'e' + String.fromCharCode(0x0301);
  const CAFE_DECOMP = 'caf' + E_COMB;
  const XH = '玄鹤';

  try {
    const app = await waitFor(() => window.ManualSearch && window.ManualSearch.docs && window.ManualSearch.docs.length === 3, 15000, 'app boot');
    await sleep(400);
    check('启动: 3 份手册', app.docs.length === 3, app.docs.map((d) => d.id).join(','));
    check('启动: CSS Custom Highlight 可用', app.getState().highlightSupported === true);

    // 材料 normal（与 cases.json 同字节：分解重音）
    const ns = await app.runMaterialCase('normal');
    check('normal: 恰好 1 个结果', ns.count === 1, 'count=' + ns.count);
    check('normal: 复制原文为 e+组合重音 完整簇', ns.results[0] && ns.results[0].original === CAFE_DECOMP, JSON.stringify(ns.results[0] && ns.results[0].original));
    const nr = [...CSS.highlights.get('manual-search-hits')][0];
    check('normal: 真实 Range 跨文本节点与 strong 且覆盖组合符',
      nr.toString() === CAFE_DECOMP && nr.startContainer.data === 'ca' &&
      nr.endContainer.data === 'fe' + String.fromCharCode(0x0301) && nr.endOffset === 3,
      nr.toString() + ' endOffset=' + nr.endOffset);
    check('normal: 正文未插入 mark', document.querySelectorAll('#manual-view mark').length === 0);

    // 材料 counterexample
    const cs = await app.runMaterialCase('counterexample');
    check('counterexample: abcd 跨块无结果', cs.count === 0, 'count=' + cs.count);

    // 第一册：跨 strong 的 Ctrl+K + 选区保持
    await app.loadDocument('quickstart'); await sleep(200);
    const ctrl = await app.search('Ctrl+K');
    const cr = [...CSS.highlights.get('manual-search-hits')].find((r) => r.toString() === 'Ctrl+K');
    check('Ctrl+K: 跨两个 strong 的真实 Range', !!cr &&
      cr.startContainer.parentElement.tagName === 'STRONG' && cr.startContainer.data === 'Ctrl' &&
      cr.endContainer.parentElement.tagName === 'STRONG' && cr.endContainer.data === 'K',
      cr ? cr.startContainer.data + '->' + cr.endContainer.data : 'missing');
    const h2 = [...document.querySelectorAll('#manual-view h2')].find((e) => e.textContent.includes('一分钟试用'));
    const sel = window.getSelection();
    const sr = document.createRange(); sr.selectNodeContents(h2);
    sel.removeAllRanges(); sel.addRange(sr);
    const selText = sel.toString(), selAnchor = sel.anchorNode;
    await app.search('命令面板'); await sleep(120);
    check('选区保持: 更新高亮后用户选区不被清掉', sel.toString() === selText && sel.anchorNode === selAnchor, JSON.stringify(sel.toString()));

    // 第二册：重音两种形式
    await app.loadDocument('projection'); await sleep(200);
    const cafe = await app.search('cafe');
    const origs = cafe.results.map((r) => r.original);
    check('cafe: 同时命中预组合与分解重音', origs.includes('caf' + E_ACUTE) && origs.includes(CAFE_DECOMP), 'count=' + cafe.count);
    check('cafe: 所有结果都有真实 Range', cafe.results.every((r) => r.hasRange));

    // 动态隐藏段落 + 点击结果滚动
    const tip = document.getElementById('demo-hidden-tip');
    const rootText = document.getElementById('manual-view').textContent;
    const tipCount = (tip.textContent.match(new RegExp(XH, 'g')) || []).length;
    const totalCount = (rootText.match(new RegExp(XH, 'g')) || []).length;
    const xh = await app.search(XH);
    check('玄鹤: 可见时结果数与正文出现次数一致', xh.count === totalCount, 'count=' + xh.count + ' total=' + totalCount);
    const items = document.querySelectorAll('[data-testid="result-item"]');
    items[items.length - 1].querySelector('[data-testid="result-select"]').click();
    await sleep(300);
    const cur = [...CSS.highlights.get('manual-search-current')][0];
    const rect = cur.getBoundingClientRect();
    const box = app.scrollEl.getBoundingClientRect();
    check('点击结果: 当前高亮 Range 已滚动进滚动容器',
      rect.top >= box.top - 6 && rect.bottom <= box.bottom + 6,
      'rect=' + Math.round(rect.top) + '..' + Math.round(rect.bottom) + ' box=' + Math.round(box.top) + '..' + Math.round(box.bottom));

    document.querySelector('[data-demo-toggle="demo-hidden-tip"]').click();
    await waitFor(() => !app.model.raw.includes('遍历器会在元素处剪枝'), 4000, 'hide reindex');
    await sleep(300);
    check('隐藏后: 段落 display:none 且段内关键词结果消失',
      getComputedStyle(tip).display === 'none' && app.getState().count === totalCount - tipCount,
      'display=' + getComputedStyle(tip).display + ' count=' + app.getState().count);
    document.querySelector('[data-demo-toggle="demo-hidden-tip"]').click();
    await waitFor(() => app.model.raw.includes('遍历器会在元素处剪枝'), 4000, 'show reindex');
    await sleep(300);
    check('重新显示: 结果恢复', app.getState().count === totalCount, 'count=' + app.getState().count);

    // recovery 竞态：给 projection 请求加“放行闸门”，制造 v1 在途、v2 已当前的时序
    await app.loadDocument('troubleshooting'); await sleep(200);
    await app.search(XH);
    const origFetch = window.fetch.bind(window);
    let releaseHold = null;
    let armed = false;
    window.__armProjectionHold = () => { armed = true; };
    window.__releaseProjectionHold = () => { if (releaseHold) releaseHold(); };
    window.fetch = async (input, init) => {
      const url = typeof input === 'string' ? input : input.url;
      if (armed && url.includes('02-projection.html')) {
        armed = false;
        await new Promise((resolve) => { releaseHold = resolve; });
      }
      return origFetch(input, init);
    };
    window.__armProjectionHold();
    document.querySelector('[data-testid="doc-item-projection"]').click(); // v1
    await sleep(500);
    document.querySelector('[data-testid="doc-item-troubleshooting"]').click(); // 回到 v2
    await waitFor(() => app.getState().docId === 'troubleshooting' && document.getElementById('edit-anchor'), 5000, 'v2 reload');
    await sleep(400);
    check('竞态: v2 为当前页且玄鹤 0 结果', app.getState().docId === 'troubleshooting' && app.getState().count === 0, app.getState().docId);
    window.__releaseProjectionHold();
    await sleep(1500);
    check('竞态: 迟到 v1 未覆盖 v2', app.getState().docId === 'troubleshooting' && app.getState().count === 0 && !!document.getElementById('edit-anchor'),
      app.getState().docId + ' count=' + app.getState().count);

    // 正文编辑后重建
    const before = await app.search('AlphaOld');
    app.toggleEdit(true);
    const anchor = document.getElementById('edit-anchor');
    anchor.textContent = 'BetaNew 新锚点';
    anchor.dispatchEvent(new Event('input', { bubbles: true }));
    await sleep(800);
    check('编辑: 防抖重建后旧锚点消失（AlphaOld 计数下降）', app.getState().count === before.count - 1,
      'before=' + before.count + ' after=' + app.getState().count);
    const beta = await app.search('BetaNew');
    check('编辑: 新词 BetaNew 可搜到', beta.count >= 1, 'count=' + beta.count);
    app.toggleEdit(false);

    // 最终画面：第二册 cafe 高亮
    await app.loadDocument('projection'); await sleep(200);
    await app.search('cafe'); await sleep(200);
    app.selectResult(0, { scroll: false }); await sleep(200);
  } catch (err) {
    lines.push('FAIL | 场景异常 | ' + (err && err.stack ? err.stack.split('\\n').slice(0, 3).join(' / ') : String(err)));
    failures++;
  }
  window.__demoReport = { lines, failures };
  document.title = failures === 0 ? 'DEMO_PASS' : 'DEMO_FAIL';
  return window.__demoReport;
})();
`;

console.log('[demo] 执行页面场景…');
// scenario 本身是一个 async IIFE 表达式语句；Runtime.evaluate + awaitPromise 会拿到其报告。
const finalReport = await evalPage(scenario);
if (!finalReport || !Array.isArray(finalReport.lines)) {
  throw new Error('页面场景未返回报告: ' + JSON.stringify(finalReport));
}
for (const line of finalReport.lines) console.log(line);
console.log(`[demo] 场景断言 ${finalReport.lines.length} 条，失败 ${finalReport.failures} 条`);

// 截图（最终 cafe 高亮画面）
try {
  const shot = await cdp('Page.captureScreenshot', { format: 'png' });
  const shotPath = path.join(artifactDir, 'browser-demo-final.png');
  fs.writeFileSync(shotPath, Buffer.from(shot.data, 'base64'));
  console.log('[demo] 截图已保存:', shotPath);
} catch (e) {
  console.warn('[demo] 截图失败:', e.message);
}

// 清理
try { ws.close(); } catch {}
try { chromeProc.kill('SIGTERM'); } catch {}
if (serverProc) { try { serverProc.kill('SIGTERM'); } catch {} }
await sleep(300);

if (finalReport.failures > 0) {
  console.error('BROWSER_DEMO_FAILED');
  process.exit(1);
}
console.log('BROWSER_DEMO_OK');
