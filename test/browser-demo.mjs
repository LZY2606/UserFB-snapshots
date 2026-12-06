// test/browser-demo.mjs
//
// 真实浏览器演示：用 Chrome DevTools Protocol 的 stdio pipe 通道驱动本机 Chrome，
// 不需要任何 TCP 端口（--remote-debugging-pipe），默认以 file:// 直接打开页面，
// 也可在 Go 服务启动后用 --url http://127.0.0.1:8080/ 走本地服务。
//
// 用法：
//   node test/browser-demo.mjs                 # headless，file:// 打开
//   node test/browser-demo.mjs --headed        # 有头模式，肉眼可见
//   node test/browser-demo.mjs --url http://127.0.0.1:8080/
//   CHROME_BIN=/path/to/chrome node test/browser-demo.mjs
//
// 演示流程对应材料三组用例，并在结尾明确区分 SIM 模拟观测与 REAL 真实观测，
// 打印可核对的坐标（布局视口 CSS 像素）与滚动增量。

import { spawn } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, '..');
const args = process.argv.slice(2);
const headed = args.includes('--headed');
const urlArg = (() => {
  const i = args.indexOf('--url');
  return i >= 0 ? args[i + 1] : null;
})();
const targetUrl = urlArg || pathToFileURL(path.join(root, 'web/index.html')).href;

const CHROME_CANDIDATES = [
  process.env.CHROME_BIN,
  '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
  '/Applications/Chromium.app/Contents/MacOS/Chromium',
  '/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge',
  '/usr/bin/google-chrome', '/usr/bin/chromium', '/usr/bin/chromium-browser',
  'C:/Program Files/Google/Chrome/Application/chrome.exe',
].filter(Boolean);

function findChrome() {
  for (const p of CHROME_CANDIDATES) {
    try { if (fs.existsSync(p)) return p; } catch { /* ignore */ }
  }
  return null;
}

// ---- 极简 CDP/pipe 客户端：4 字节类型 + 4 字节长度 + JSON ----
class CDP {
  constructor(child) {
    this.child = child;
    this.nextId = 1;
    this.pending = new Map();
    this.sessions = new Map();
    this.eventWaiters = [];
    this.buffer = Buffer.alloc(0);
    child.stdio[3].on('data', (chunk) => this.#onData(chunk));
    child.stderr.on('data', (d) => { this.stderrTail = (this.stderrTail || '') + d; });
    child.on('exit', (code) => {
      this.exitCode = code;
      for (const [, p] of this.pending) p.reject(new Error('chrome exited: ' + code));
    });
  }

  #onData(chunk) {
    this.buffer = Buffer.concat([this.buffer, chunk]);
    while (this.buffer.length >= 8) {
      const len = this.buffer.readUInt32LE(4);
      if (this.buffer.length < 8 + len) break;
      const msg = JSON.parse(this.buffer.subarray(8, 8 + len).toString('utf8'));
      this.buffer = this.buffer.subarray(8 + len);
      if (msg.id && this.pending.has(msg.id)) {
        const { resolve, reject } = this.pending.get(msg.id);
        this.pending.delete(msg.id);
        msg.error ? reject(new Error(JSON.stringify(msg.error))) : resolve(msg.result);
      } else if (msg.method) {
        if (msg.sessionId) {
          const q = this.sessions.get(msg.sessionId);
          q && q.push(msg);
        }
        for (let i = this.eventWaiters.length - 1; i >= 0; i--) {
          if (this.eventWaiters[i](msg)) this.eventWaiters.splice(i, 1);
        }
      }
    }
  }

  send(method, params = {}, sessionId) {
    const id = this.nextId++;
    const payload = { id, method, params };
    if (sessionId) payload.sessionId = sessionId;
    const json = Buffer.from(JSON.stringify(payload));
    const header = Buffer.alloc(8);
    header.writeUInt32LE(0, 0);
    header.writeUInt32LE(json.length, 4);
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.child.stdio[4].write(Buffer.concat([header, json]));
    });
  }

  waitEvent(method, sessionId) {
    return new Promise((resolve) => {
      this.eventWaiters.push((msg) => {
        if (msg.method === method && (!sessionId || msg.sessionId === sessionId)) {
          resolve(msg);
          return true;
        }
        return false;
      });
    });
  }

  sessionQueue(sessionId) {
    if (!this.sessions.has(sessionId)) this.sessions.set(sessionId, []);
    return this.sessions.get(sessionId);
  }

  async evaluate(expression, sessionId) {
    const res = await this.send('Runtime.evaluate', {
      expression, awaitPromise: true, returnByValue: true, timeout: 15000,
    }, sessionId);
    if (res.exceptionDetails) {
      throw new Error('页面异常: ' + JSON.stringify(res.exceptionDetails.exception?.value || res.exceptionDetails.text));
    }
    return res.result.value;
  }
}

async function main() {
  const chromeBin = findChrome();
  if (!chromeBin) {
    console.error('未找到 Chrome/Chromium。设置 CHROME_BIN 环境变量指向浏览器可执行文件后重试。');
    process.exit(2);
  }
  const profileDir = fs.mkdtempSync(path.join(os.tmpdir(), 'viewport-shell-cdp-'));
  const chromeArgs = [
    ...(headed ? [] : ['--headless=new']),
    '--no-first-run', '--no-default-browser-check',
    '--remote-debugging-pipe',
    '--user-data-dir=' + profileDir,
    '--window-size=390,844',
    'about:blank',
  ];
  const child = spawn(chromeBin, chromeArgs, {
    stdio: ['ignore', 'pipe', 'pipe', 'pipe', 'pipe'],
  });
  const cdp = new CDP(child);

  const fail = (msg) => {
    console.error('✗ ' + msg);
    console.error('Chrome stderr 尾部:\n' + (cdp.stderrTail || '(无)').split('\n').slice(-12).join('\n'));
    try { child.kill('SIGKILL'); } catch { /* ignore */ }
    process.exit(1);
  };

  let version;
  try {
    version = await cdp.send('Browser.getVersion');
  } catch (e) {
    fail('CDP 握手失败（受限沙箱可能禁止浏览器创建 socket）：' + e.message);
    return;
  }
  console.log('浏览器:', version.product);
  console.log('打开页面:', targetUrl, '\n');

  await cdp.send('Target.setAutoAttach', { autoAttach: true, waitForDebuggerOnStart: false, flatten: true });
  const attached = await cdp.waitEvent('Target.attachedToTarget');
  const sessionId = attached.params.sessionId;
  if (attached.params.targetInfo.type !== 'page') fail('首个 target 不是 page');

  await cdp.send('Page.enable', {}, sessionId);
  await cdp.send('Runtime.enable', {}, sessionId);
  // 移动设备模拟：390x844 逻辑像素、触摸、DPR 3
  await cdp.send('Emulation.setDeviceMetricsOverride', {
    width: 390, height: 844, deviceScaleFactor: 3, mobile: true,
  }, sessionId);
  await cdp.send('Emulation.setEmitTouchEventsForMouse', { enabled: true, configuration: 'mobile' }, sessionId);

  await cdp.send('Page.navigate', { url: targetUrl }, sessionId);
  await cdp.waitEvent('Page.loadEventFired', sessionId);

  // 等模块脚本挂载调试入口
  for (let i = 0; i < 50; i++) {
    const ready = await cdp.evaluate('!!window.__viewportApp', sessionId);
    if (ready) break;
    await new Promise((r) => setTimeout(r, 100));
  }
  const bootOk = await cdp.evaluate('!!window.__viewportApp', sessionId);
  if (!bootOk) fail('页面模块未加载 window.__viewportApp（file:// 下若被拦截，请改用 --url 走 Go 服务）');

  const report = await cdp.evaluate(`(async () => {
    const app = window.__viewportApp;
    const out = { steps: [], assertions: [] };
    const check = (name, cond) => out.assertions.push({ name, ok: !!cond });
    // 程序化滚动已被应用壳抑制，不会产生复检日志；等两帧确保调整帧跑完
    const flush = async () => { await app.nextFrame(); await app.nextFrame(); };
    const newEntries = (marker) => app.logs.slice(marker);

    // 1) 启动即标记模拟来源
    out.steps.push({ step: 'boot', source: app.logs[0].source, reason: app.logs[0].reason });
    check('boot 标记 sim', app.logs[0].source === 'sim');

    // 2) sim 模式聚焦字段 a：产生一次基于最新几何的调整
    app.focusField('a');
    let marker = app.logs.length;
    await flush();
    let entries = newEntries(marker);
    let e = entries[0];
    out.steps.push({
      step: 'sim-focus-a', source: e.source, reason: e.reason,
      deltaInner: e.deltaInner, deltaOuter: e.deltaOuter, total: e.total,
      visible: e.visible, caretAfter: e.caretAfter, satisfied: e.satisfied,
      followUpEntries: entries.length - 1,
    });
    check('复检帧不再累加位移', entries.slice(1).every((x) => x.total === 0));

    // 3) 键盘弹出后聚焦最底部字段 l：内层优先、余量外传，光标不得被操作条遮住
    app.replay('keyboard-open');
    app.focusField('l');
    marker = app.logs.length;
    await flush();
    entries = newEntries(marker);
    e = entries[0];
    out.steps.push({
      step: 'sim-keyboard-focus-l', source: e.source, reason: e.reason,
      needed: e.needed, capacityInner: e.capacityInner, capacityOuter: e.capacityOuter,
      deltaInner: e.deltaInner, deltaOuter: e.deltaOuter, total: e.total,
      visible: e.visible, caretAfter: e.caretAfter, satisfied: e.satisfied,
    });
    check('键盘下光标底边不越过可见底边', e.caretAfter.bottom <= e.visible.bottom + 0.001);
    check('位移在内层先消费', Math.abs(e.total - (e.deltaInner + e.deltaOuter)) < 0.001);
    check('复检帧不再累加位移', entries.slice(1).every((x) => x.total === 0));

    // 4) 组合重放 + 焦点切换发生在同一帧：只允许产生一条调整日志（合并为一次）
    marker = app.logs.length;
    app.replay('combo');
    app.focusField('j');
    await flush();
    entries = newEntries(marker);
    e = entries[0];
    out.steps.push({
      step: 'sim-combo-coalesced', source: e.source,
      logEntries: entries.length,
      coalesced: e.coalesced, seq: e.seq, reason: e.reason,
      deltaInner: e.deltaInner, deltaOuter: e.deltaOuter,
      visible: e.visible, caretAfter: e.caretAfter,
    });
    check('连续事件合并为一次调整', entries.length === 1);
    check('该帧合并计数 >=1（replay 与 focus 同帧）', e.coalesced >= 1);

    // 5) 切换真实观测：visualViewport 实时坐标，标签必须为 real
    app.setMode('real');
    await app.nextFrame();
    const real = app.observation();
    const vv = window.visualViewport;
    out.steps.push({
      step: 'real-visualviewport', source: real.source,
      visualViewport: {
        offsetTop: vv.offsetTop, offsetLeft: vv.offsetLeft,
        width: vv.width, height: vv.height, scale: vv.scale,
      },
      visible: real.visible, occluder: real.occluder, occludedBottom: real.occludedBottom,
    });
    check('真实通道标记 real', real.source === 'real');
    check('真实可视视口尺寸为正数', vv.width > 0 && vv.height > 0);

    // 6) 模拟/真实来源不得串标
    const simObs = app.model.observe();
    check('模拟通道仍标记 sim', simObs.source === 'sim');
    check('两类观测对象不同源', simObs.source !== real.source);
    return out;
  })()`, sessionId);

  await cdp.send('Browser.close');
  let printed = false;
  const printOnce = () => {
    if (printed) return;
    printed = true;
    printReport(report); // 内部 process.exit
  };
  child.on('exit', printOnce);
  setTimeout(() => { try { child.kill('SIGKILL'); } catch { /* ignore */ } printOnce(); }, 3000);
}

function printReport(report) {
  console.log('==== 真实浏览器演示报告（坐标均为布局视口 CSS 逻辑像素）====\n');
  for (const s of report.steps) {
    const tag = s.source === 'real' ? 'REAL 真实观测' : s.source === 'sim' ? 'SIM  模拟观测' : '—';
    console.log(`● ${s.step}  [${tag}]`);
    console.log(JSON.stringify(s, null, 1));
    console.log('');
  }
  console.log('---- 断言 ----');
  let allOk = true;
  for (const a of report.assertions) {
    console.log((a.ok ? '✓ ' : '✗ ') + a.name);
    allOk = allOk && a.ok;
  }
  console.log(allOk ? '\nBROWSER_DEMO_OK' : '\nBROWSER_DEMO_FAILED');
  process.exit(allOk ? 0 : 1);
}

main().catch((e) => {
  console.error(e);
  process.exit(1);
});
