#!/usr/bin/env node
/**
 * scripts/replay-cdp.mjs —— 多标签竞态 / 事务失败 / 阻塞等待的真实浏览器可重放脚本。
 *
 * 零第三方依赖：Node 内置 WebSocket + Chrome DevTools Protocol 驱动本机 Chrome/Chromium，
 * 自动启动 node server.js（也可用 BASE_URL 指向已运行的服务器），打开检查器与写入标签，
 * 按 REPLAY.md 的步骤真实点击并断言 IndexedDB 最终状态与网络请求边界。
 *
 * 用法：
 *   npm run replay:chrome                 # 自动起服务 + 找 Chrome
 *   CHROME_PATH=/path/to/chrome npm run replay:chrome
 *   BASE_URL=http://127.0.0.1:8765 npm run replay:chrome   # 复用已启动的服务器
 *   REPLAY_PORT=8800 CDP_PORT=9333 npm run replay:chrome
 *
 * 要求 Node >= 22（内置 WebSocket）与本机 Chrome/Chromium；需要允许回环端口绑定
 * （某些受限沙箱会禁止 listen，此时请在普通终端运行，或按 REPLAY.md 手工步骤操作）。
 */

import { spawn, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import os from 'node:os';
import { fileURLToPath } from 'node:url';

const ROOT = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const PORT = Number(process.env.REPLAY_PORT || 8791);
const CDP_PORT = Number(process.env.CDP_PORT || 9222);
const BASE_URL = process.env.BASE_URL || `http://127.0.0.1:${PORT}`;
const PROFILE_DIR = path.join(fs.mkdtempSync(path.join(os.tmpdir(), 'idb-replay-profile-')));

const failures = [];
const passes = [];
function check(name, cond, detail = '') {
  if (cond) {
    passes.push(name);
    console.log(`  \x1b[32mPASS\x1b[0m ${name}`);
  } else {
    failures.push({ name, detail });
    console.log(`  \x1b[31mFAIL\x1b[0m ${name} ${detail ? '— ' + detail : ''}`);
  }
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function findChrome() {
  if (process.env.CHROME_PATH && fs.existsSync(process.env.CHROME_PATH)) return process.env.CHROME_PATH;
  const candidates = [
    '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
    '/Applications/Google Chrome Canary.app/Contents/MacOS/Google Chrome Canary',
    '/Applications/Chromium.app/Contents/MacOS/Chromium',
    '/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge',
    '/usr/bin/google-chrome',
    '/usr/bin/google-chrome-stable',
    '/usr/bin/chromium',
    '/usr/bin/chromium-browser',
    'C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe',
    'C:\\Program Files (x86)\\Google\\Chrome\\Application\\chrome.exe',
  ];
  for (const c of candidates) if (fs.existsSync(c)) return c;
  for (const bin of ['google-chrome', 'google-chrome-stable', 'chromium', 'chromium-browser', 'chrome']) {
    const r = spawnSync('bash', ['-lc', `command -v ${bin}`], { encoding: 'utf8' });
    if (r.status === 0 && r.stdout.trim()) return r.stdout.trim();
  }
  return null;
}

async function waitForHttp(url, { timeoutMs = 20000, expectJson = false } = {}) {
  const deadline = Date.now() + timeoutMs;
  let lastErr;
  while (Date.now() < deadline) {
    try {
      const res = await fetch(url);
      if (res.ok) return expectJson ? await res.json() : res;
      lastErr = new Error(`HTTP ${res.status}`);
    } catch (err) {
      lastErr = err;
    }
    await sleep(300);
  }
  throw new Error(`等待 ${url} 超时：${lastErr?.message || lastErr}`);
}

/* ---------------- 极简 CDP 客户端（flatten session） ---------------- */

class CDP {
  constructor(wsUrl) {
    this.ws = new WebSocket(wsUrl);
    this.nextId = 1;
    this.pending = new Map();
    this.eventListeners = [];
    this.ready = new Promise((resolve, reject) => {
      this.ws.addEventListener('open', () => resolve());
      this.ws.addEventListener('error', () => reject(new Error('CDP WebSocket 连接失败')));
    });
    this.ws.addEventListener('message', (ev) => {
      let msg;
      try {
        msg = JSON.parse(ev.data);
      } catch {
        return;
      }
      if (msg.id && this.pending.has(msg.id)) {
        const { resolve, reject } = this.pending.get(msg.id);
        this.pending.delete(msg.id);
        if (msg.error) reject(new Error(`${msg.method || 'CDP'}: ${msg.error.message || JSON.stringify(msg.error)}`));
        else resolve(msg.result);
      } else if (msg.method) {
        for (const fn of this.eventListeners) fn(msg);
      }
    });
  }
  async send(method, params = {}, sessionId) {
    await this.ready;
    const id = this.nextId++;
    const message = { id, method, params };
    if (sessionId) message.sessionId = sessionId;
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject, method });
      this.ws.send(JSON.stringify(message));
    });
  }
  onEvent(fn) {
    this.eventListeners.push(fn);
  }
  close() {
    try {
      this.ws.close();
    } catch {}
  }
}

class Page {
  constructor(cdp, targetId, sessionId, label) {
    this.cdp = cdp;
    this.targetId = targetId;
    this.sessionId = sessionId;
    this.label = label;
    this.console = [];
    this.exceptions = [];
    this.requests = [];
    cdp.onEvent((msg) => {
      if (msg.sessionId !== sessionId) return;
      if (msg.method === 'Runtime.consoleAPICalled') {
        const text = (msg.params.args || []).map((a) => a.value ?? a.description ?? '').join(' ');
        this.console.push(`[${msg.params.type}] ${text}`);
      } else if (msg.method === 'Runtime.exceptionThrown') {
        this.exceptions.push(msg.params.exceptionDetails?.exception?.description || msg.params.exceptionDetails?.text || 'exception');
      } else if (msg.method === 'Network.requestWillBeSent') {
        this.requests.push({ method: msg.params.request.method, url: msg.params.request.url });
      }
    });
  }
  async enable() {
    await this.cdp.send('Page.enable', {}, this.sessionId);
    await this.cdp.send('Runtime.enable', {}, this.sessionId);
    await this.cdp.send('Network.enable', {}, this.sessionId);
  }
  async eval(expression, { awaitPromise = true } = {}) {
    const res = await this.cdp.send(
      'Runtime.evaluate',
      { expression, awaitPromise, returnByValue: true, userGesture: true },
      this.sessionId,
    );
    if (res.exceptionDetails) {
      throw new Error(`[${this.label}] 页面求值异常: ${res.exceptionDetails.exception?.description || res.exceptionDetails.text}`);
    }
    return res.result?.value;
  }
  async waitFor(expressionOrFn, { timeoutMs = 20000, intervalMs = 200 } = {}) {
    const expr = typeof expressionOrFn === 'function' ? `(${expressionOrFn.toString()})()` : expressionOrFn;
    const deadline = Date.now() + timeoutMs;
    let last;
    while (Date.now() < deadline) {
      try {
        const v = await this.eval(expr);
        if (v) return v;
      } catch (err) {
        last = err;
      }
      await sleep(intervalMs);
    }
    throw new Error(`[${this.label}] waitFor 超时: ${expr.slice(0, 160)}${last ? ' / ' + last.message : ''}`);
  }
  async click(selector) {
    await this.eval(`document.querySelector(${JSON.stringify(selector)}).click()`);
  }
  async setValue(selector, value) {
    await this.eval(`(() => {
      const el = document.querySelector(${JSON.stringify(selector)});
      if (!el) throw new Error('missing ${selector}');
      el.value = ${JSON.stringify(value)};
      el.dispatchEvent(new Event('input', { bubbles: true }));
      el.dispatchEvent(new Event('change', { bubbles: true }));
    })()`);
  }
  async setCheckbox(selector, checked) {
    await this.eval(`(() => {
      const el = document.querySelector(${JSON.stringify(selector)});
      if (!el) throw new Error('missing ${selector}');
      if (el.checked !== ${checked}) { el.checked = ${checked}; el.dispatchEvent(new Event('change', { bubbles: true })); }
    })()`);
  }
  async text(selector) {
    return this.eval(`document.querySelector(${JSON.stringify(selector)})?.textContent ?? null`);
  }
  async attr(selector, attr) {
    return this.eval(`document.querySelector(${JSON.stringify(selector)})?.getAttribute(${JSON.stringify(attr)}) ?? null`);
  }
  /** 直接在页面上下文用原生 IndexedDB 读取（独立于 UI 流程做最终断言）。 */
  async idbKeys(store) {
    return this.eval(`new Promise((resolve, reject) => {
      const req = indexedDB.open('storage-inspector-demo');
      req.onerror = () => reject(req.error);
      req.onsuccess = () => {
        const db = req.result;
        if (!db.objectStoreNames.contains(${JSON.stringify(store)})) { resolve(null); return; }
        const tx = db.transaction(${JSON.stringify(store)}, 'readonly');
        const r = tx.objectStore(${JSON.stringify(store)}).getAllKeys();
        r.onsuccess = () => resolve(r.result.map(k => String(k)));
        r.onerror = () => reject(r.error);
      };
    })`);
  }
  async idbKv() {
    return this.eval(`new Promise((resolve, reject) => {
      const req = indexedDB.open('storage-inspector-demo');
      req.onerror = () => reject(req.error);
      req.onsuccess = () => {
        const db = req.result;
        const tx = db.transaction('kv', 'readonly');
        const r = tx.objectStore('kv').getAll();
        const k = tx.objectStore('kv').getAllKeys();
        let keys, vals;
        k.onsuccess = () => { keys = k.result.map(String); };
        r.onsuccess = () => { vals = r.result; };
        tx.oncomplete = () => resolve(keys.map((key, i) => [key, vals[i]]));
        tx.onabort = () => reject(tx.error);
      };
    })`);
  }
}

async function openPage(cdp, url, label) {
  const { targetId } = await cdp.send('Target.createTarget', { url: 'about:blank' });
  const { sessionId } = await cdp.send('Target.attachToTarget', { targetId, flatten: true });
  const page = new Page(cdp, targetId, sessionId, label);
  await page.enable();
  await cdp.send('Page.navigate', { url }, sessionId);
  await page.waitFor(`document.readyState === 'complete'`, { timeoutMs: 20000 });
  return page;
}

/* ---------------- 主流程 ---------------- */

async function main() {
  console.log('== IndexedDB 清除检查器 · 真实浏览器回放 ==');
  const chromePath = findChrome();
  if (!chromePath) {
    console.error('未找到 Chrome/Chromium：设置 CHROME_PATH 或在普通终端按 REPLAY.md 手工步骤执行。');
    process.exit(2);
  }
  if (typeof WebSocket === 'undefined') {
    console.error('当前 Node 缺少全局 WebSocket（需要 Node >= 22）。可改用 REPLAY.md 手工步骤。');
    process.exit(2);
  }
  console.log(`Chrome: ${chromePath}`);

  let serverProc = null;
  if (!process.env.BASE_URL) {
    serverProc = spawn(process.execPath, ['server.js'], {
      cwd: ROOT,
      env: { ...process.env, PORT: String(PORT), HOST: '127.0.0.1' },
      stdio: ['ignore', 'pipe', 'pipe'],
    });
    serverProc.stdout.on('data', (d) => process.stdout.write(`[server] ${d}`));
    serverProc.stderr.on('data', (d) => process.stderr.write(`[server:err] ${d}`));
  }
  const cleanup = () => {
    try { chromeProc?.kill(); } catch {}
    try { serverProc?.kill(); } catch {}
    try { fs.rmSync(PROFILE_DIR, { recursive: true, force: true }); } catch {}
  };
  process.on('SIGINT', () => { cleanup(); process.exit(130); });
  process.on('exit', cleanup);

  await waitForHttp(`${BASE_URL}/healthz`, { timeoutMs: 20000 });
  console.log(`服务就绪: ${BASE_URL}`);

  const chromeProc = spawn(chromePath, [
    '--headless=new',
    '--no-sandbox',
    '--disable-setuid-sandbox',
    '--disable-gpu',
    '--disable-dev-shm-usage',
    `--remote-debugging-port=${CDP_PORT}`,
    '--remote-allow-origins=*',
    `--user-data-dir=${PROFILE_DIR}`,
    '--no-first-run',
    '--no-default-browser-check',
    'about:blank',
  ], { stdio: ['ignore', 'pipe', 'pipe'] });
  chromeProc.stderr.on('data', () => { /* 忽略 Chrome 噪声日志 */ });

  const versionInfo = await waitForHttp(`http://127.0.0.1:${CDP_PORT}/json/version`, { timeoutMs: 25000, expectJson: true });
  const cdp = new CDP(versionInfo.webSocketDebuggerUrl);
  await cdp.ready;
  await cdp.send('Target.setDiscoverTargets', { discover: true });

  const inspector = await openPage(cdp, `${BASE_URL}/`, 'inspector');
  const writer = await openPage(cdp, `${BASE_URL}/writer.html`, 'writer');

  // 等待两页模块加载、peer 登记与控件就绪。
  await inspector.waitFor(`document.querySelector('#btn-seed') && document.querySelector('#tab-id-text').textContent !== '—'`);
  await writer.waitFor(`document.querySelector('#btn-w-seed') && document.querySelector('#tab-id-text').textContent !== '—'`);
  await sleep(800); // 等首轮心跳/登记

  /* ---- 场景 0：播种 ---- */
  console.log('\n-- 场景 0：初始化演示数据 --');
  await inspector.waitFor(`!document.querySelector('#btn-seed').disabled`, { timeoutMs: 10000 });
  await inspector.click('#btn-seed');
  await inspector.waitFor(`document.querySelector('#seed-status').textContent.includes('就绪')`, { timeoutMs: 30000 });
  await inspector.waitFor(`document.querySelector('#db-current-version').textContent === '2'`);
  await writer.click('#btn-w-refresh-counts');
  await writer.waitFor(`document.querySelector('#w-counts').textContent.includes('events=5')`, { timeoutMs: 15000 });
  const counts = await writer.text('#w-counts');
  check('写入标签计数显示 events=5/sessions=2/kv=2', /events=5/.test(counts || '') && /sessions=2/.test(counts || '') && /kv=2/.test(counts || ''), counts);

  /* ---- 场景 N：normal —— 预览后新增的同前缀键必须存活 ---- */
  console.log('\n-- 场景 N（normal）：精确计划删除，计划外同前缀键保留 --');
  await inspector.setValue('#condition-type', 'prefix');
  await inspector.eval(`document.querySelector('#condition-type').dispatchEvent(new Event('change',{bubbles:true}))`);
  await inspector.setValue('#condition-prefix', 'session:s1:');
  await inspector.click('#btn-preview');
  await inspector.waitFor(`document.querySelector('#plan-count').textContent === '3'`, { timeoutMs: 15000 });
  const planVersion = await inspector.text('#plan-version');
  check('预览冻结版本 v2 与 3 个 S1 键', planVersion === 'v2', planVersion);

  await writer.click('#btn-w-add-late');
  await writer.waitFor(`document.querySelector('#w-log-list').textContent.includes('session:s1:late')`, { timeoutMs: 15000 });
  await sleep(500);

  await inspector.click('#btn-confirm-delete');
  await inspector.waitFor(`document.querySelector('#result-panel').dataset.state === 'committed'`, { timeoutMs: 25000 });
  const committedText = await inspector.text('#result-panel');
  check('检查器报告单事务提交清除', committedText.includes('已清除') && committedText.includes('session:s1:e1'));
  check('结果面板列出计划外存活键 session:s1:late', committedText.includes('session:s1:late'));
  const eventKeys = await inspector.idbKeys('events');
  check('IndexedDB 中 S1 计划三键已删', ['session:s1:e1', 'session:s1:e2', 'session:s1:e3'].every((k) => !eventKeys.includes(k)), JSON.stringify(eventKeys));
  check('IndexedDB 中预览后新增的 session:s1:late 保留', eventKeys.includes('session:s1:late'), JSON.stringify(eventKeys));
  check('IndexedDB 中 S2 键全部保留', eventKeys.includes('session:s2:e1') && eventKeys.includes('session:s2:e2'), JSON.stringify(eventKeys));

  /* ---- 场景 C：counterexample —— 值摘要变化拦截 ---- */
  console.log('\n-- 场景 C（counterexample）：值变化 -> 停止并要求重新预览 --');
  await inspector.setValue('#store-select', 'kv');
  await inspector.waitFor(`document.querySelector('#store-key-count').textContent === '2'`, { timeoutMs: 15000 });
  await inspector.setValue('#condition-type', 'exact');
  await inspector.eval(`document.querySelector('#condition-type').dispatchEvent(new Event('change',{bubbles:true}))`);
  await inspector.setValue('#condition-exact', 'a');
  await inspector.click('#btn-preview');
  await inspector.waitFor(`document.querySelector('#plan-count').textContent === '1'`);
  await writer.click('#btn-w-modify-a');
  await writer.waitFor(`document.querySelector('#w-log-list').textContent.includes('a:v2')`);
  await inspector.click('#btn-confirm-delete');
  await inspector.waitFor(`document.querySelector('#result-panel').dataset.state === 'stale'`, { timeoutMs: 25000 });
  const staleText = await inspector.text('#result-panel');
  check('重验面板报告值变化 a:v1 -> a:v2', staleText.includes('值已变化') && staleText.includes('a:v1') && staleText.includes('a:v2'));
  const confirmDisabled = await inspector.attr('#btn-confirm-delete', 'disabled');
  check('失效计划的确认按钮被禁用', confirmDisabled !== null);
  const kvAfterChange = await inspector.idbKv();
  const aRow = (kvAfterChange || []).find(([k]) => k === 'a');
  check('a 未被删除且仍为 a:v2', aRow && aRow[1] === 'a:v2', JSON.stringify(kvAfterChange));

  // 重新预览后再清除（恢复路径）
  await inspector.click('#btn-regenerate');
  await inspector.waitFor(`document.querySelector('#plan-status-chip').textContent.includes('有效')`, { timeoutMs: 15000 });
  await inspector.click('#btn-confirm-delete');
  await inspector.waitFor(`document.querySelector('#result-panel').dataset.state === 'committed'`, { timeoutMs: 25000 });
  const kvAfterRepreview = await inspector.idbKv();
  check('重新预览后确认可删除当前 a', !(kvAfterRepreview || []).some(([k]) => k === 'a'), JSON.stringify(kvAfterRepreview));

  /* ---- 场景 R：recovery —— 事务失败原子回滚 ---- */
  console.log('\n-- 场景 R（recovery）：在 b 处注入失败 -> a,b 均保留 --');
  await writer.click('#btn-w-seed');
  await writer.waitFor(`document.querySelector('#w-counts').textContent.includes('kv=2')`, { timeoutMs: 30000 });
  await inspector.waitFor(`document.querySelector('#store-key-count').textContent === '2'`, { timeoutMs: 15000 });
  await inspector.setValue('#condition-type', 'exact');
  await inspector.eval(`document.querySelector('#condition-type').dispatchEvent(new Event('change',{bubbles:true}))`);
  await inspector.setValue('#condition-exact', 'a,b');
  await inspector.click('#btn-preview');
  await inspector.waitFor(`document.querySelector('#plan-count').textContent === '2'`);
  await inspector.setCheckbox('#fault-toggle', true);
  // 明确选择 b 对应的故障键（下拉第二项）
  await inspector.eval(`(() => { const s=document.querySelector('#fault-key'); const opt=[...s.options].find(o=>o.textContent.includes('. b')); if(!opt) throw new Error('b option missing'); s.value=opt.value; s.dispatchEvent(new Event('change',{bubbles:true})); })()`);
  await inspector.click('#btn-confirm-delete');
  await inspector.waitFor(`document.querySelector('#result-panel').dataset.state === 'failed'`, { timeoutMs: 25000 });
  const failText = await inspector.text('#result-panel');
  check('失败面板说明事务回滚无半删', failText.includes('回滚') && failText.includes('摘要一致'));
  const kvAfterAbort = await inspector.idbKv();
  check('回滚后 a=a:v1、b=b:v1 均保留', JSON.stringify(kvAfterAbort) === JSON.stringify([['a', 'a:v1'], ['b', 'b:v1']]), JSON.stringify(kvAfterAbort));

  await inspector.setCheckbox('#fault-toggle', false);
  await inspector.click('#btn-retry-delete');
  await inspector.waitFor(`document.querySelector('#result-panel').dataset.state === 'committed'`, { timeoutMs: 25000 });
  const kvAfterRetry = await inspector.idbKv();
  check('关闭注入重试后 a,b 同事务删除', (kvAfterRetry || []).length === 0, JSON.stringify(kvAfterRetry));

  /* ---- 场景 B：阻塞来源可见 + 取消等待 + 放行后后台完成 ---- */
  console.log('\n-- 场景 B（blocked）：写入标签持连接阻塞删库，显示来源并可取消 --');
  await writer.setCheckbox('#hold-toggle', true);
  await writer.waitFor(`document.querySelector('#hold-status').textContent.includes('持有中')`, { timeoutMs: 15000 });
  await sleep(1200); // 心跳登记刷新
  await inspector.click('#btn-delete-db');
  await inspector.waitFor(`!document.querySelector('#blocked-panel').classList.contains('hidden')`, { timeoutMs: 15000 });
  await inspector.waitFor(`document.querySelector('#blocker-sources').textContent.includes('写入标签')`, { timeoutMs: 8000 });
  const sourceText = await inspector.text('#blocker-sources');
  check('阻塞来源列出写入标签及其 writer-hold 连接', sourceText.includes('写入标签') && sourceText.includes('writer-hold'), sourceText.slice(0, 300));

  await inspector.click('#btn-cancel-wait');
  await inspector.waitFor(`document.querySelector('#blocked-panel').textContent.includes('已取消等待')`);
  const cancelLog = await inspector.text('#log-list');
  check('取消等待写入日志且不声称已清除', cancelLog.includes('取消等待') && !/已清除|删除成功/.test((await inspector.text('#result-panel')) || ''));

  // 写入标签侧收到 versionchange 横幅，手动放行
  await writer.waitFor(`!document.querySelector('#w-remote-banner').classList.contains('hidden')`, { timeoutMs: 10000 });
  await writer.click('#w-banner-release');
  await writer.waitFor(`document.querySelector('#hold-status').textContent.includes('未持有')`);
  await inspector.waitFor(`document.querySelector('#log-list').textContent.includes('后台删除请求最终成功')`, { timeoutMs: 20000 });
  check('取消后请求在放行时后台完成，且以后台事件如实记录', (await inspector.text('#log-list')).includes('后台删除请求最终成功'));

  /* ---- 场景 U：升级阻塞同样可显示来源与取消 ---- */
  console.log('\n-- 场景 U（upgrade blocked）：升级被阻塞、来源可见、可取消 --');
  await writer.click('#btn-w-seed');
  await writer.waitFor(`document.querySelector('#w-counts').textContent.includes('kv=2')`, { timeoutMs: 30000 });
  await writer.setCheckbox('#hold-toggle', false);
  await sleep(300);
  await writer.setCheckbox('#hold-toggle', true);
  await writer.waitFor(`document.querySelector('#hold-status').textContent.includes('持有中')`);
  await sleep(1200);
  await inspector.click('#btn-upgrade-db');
  await inspector.waitFor(`!document.querySelector('#blocked-panel').classList.contains('hidden')`, { timeoutMs: 15000 });
  await inspector.waitFor(`document.querySelector('#blocker-sources').textContent.includes('写入标签')`, { timeoutMs: 8000 });
  check('升级阻塞面板同样显示写入标签来源', (await inspector.text('#blocker-sources')).includes('writer-hold'));
  await inspector.click('#btn-cancel-wait');
  await inspector.waitFor(`document.querySelector('#blocked-panel').textContent.includes('已取消等待')`);
  await writer.waitFor(`!document.querySelector('#w-remote-banner').classList.contains('hidden')`, { timeoutMs: 10000 });
  await writer.click('#w-banner-release');
  await inspector.waitFor(`document.querySelector('#log-list').textContent.includes('后台升级请求最终成功')`, { timeoutMs: 20000 });
  check('升级取消后放行，后台升级完成被如实记录', true);

  /* ---- 网络边界：前端不得请求后端删除数据 ---- */
  console.log('\n-- 网络边界：只允许同源静态 GET --');
  const allRequests = [...inspector.requests, ...writer.requests];
  const mutating = allRequests.filter((r) => !['GET', 'HEAD', 'OPTIONS'].includes(r.method));
  const suspicious = allRequests.filter((r) => /\/api\/|delete|clear|remove/i.test(new URL(r.url).pathname) && !r.url.includes('REPLAY.md'));
  check('浏览器页面没有任何非 GET 后端请求', mutating.length === 0, JSON.stringify(mutating));
  check('没有任何指向后端删除/清除路径的请求', suspicious.length === 0, JSON.stringify(suspicious));
  const staticHosts = new Set(allRequests.map((r) => new URL(r.url).origin));
  check('所有请求都指向本地同源服务', [...staticHosts].every((o) => o === BASE_URL), JSON.stringify([...staticHosts]));
  const pageExceptions = [...inspector.exceptions, ...writer.exceptions];
  check('两个页面均无未捕获异常', pageExceptions.length === 0, pageExceptions.slice(0, 3).join(' | '));

  /* ---- 汇总 ---- */
  cdp.close();
  cleanup();
  console.log(`\n== 回放结果：${passes.length} 通过，${failures.length} 失败 ==`);
  if (failures.length) {
    for (const f of failures) console.log(`  FAIL ${f.name}: ${f.detail}`);
    process.exit(1);
  }
  console.log('REPLAY_CHROME_OK');
  process.exit(0);
}

main().catch((err) => {
  console.error('\n回放脚本执行异常：', err);
  process.exit(1);
});
