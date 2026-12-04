/**
 * Local Node.js host-dialog proxy server.
 *
 * Owns one global monotonic event sequence for every mutation (create,
 * draft, click, timeout, wait, window close) and pushes state to browsers
 * over Server-Sent Events. Browser dialogs are rendered by the page; no
 * system-native modal is ever used.
 */

import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import {fileURLToPath, pathToFileURL} from 'node:url';
import {DialogBroker, DEFAULT_WINDOWS} from './lib/engine.js';
import {runScenario, SCENARIO_ORDER} from './lib/scenarios.js';

const ROOT = path.dirname(fileURLToPath(import.meta.url));
const PUBLIC_DIR = path.join(ROOT, 'public');
const JSON_LIMIT = 32 * 1024;

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.json': 'application/json; charset=utf-8',
};

function sendJson(res, status, body) {
  const data = JSON.stringify(body);
  res.writeHead(status, {
    'content-type': 'application/json; charset=utf-8',
    'cache-control': 'no-store',
    'content-length': Buffer.byteLength(data),
  });
  res.end(data);
}

function readJson(req) {
  return new Promise((resolve, reject) => {
    let size = 0;
    const chunks = [];
    req.on('data', (chunk) => {
      size += chunk.length;
      if (size > JSON_LIMIT) {
        reject(Object.assign(new Error('request body too large'), {status: 413}));
        req.destroy();
        return;
      }
      chunks.push(chunk);
    });
    req.on('end', () => {
      if (!chunks.length) return resolve({});
      try {
        resolve(JSON.parse(Buffer.concat(chunks).toString('utf8')));
      } catch {
        reject(Object.assign(new Error('invalid JSON body'), {status: 400}));
      }
    });
    req.on('error', reject);
  });
}

const POST_PATHS = new Set(['/api/reset', '/api/requests', '/api/waits']);
const POST_PATTERNS = [
  /^\/api\/scenarios\/[^/]+$/,
  /^\/api\/requests\/[^/]+\/draft$/,
  /^\/api\/requests\/[^/]+\/click$/,
  /^\/api\/requests\/[^/]+\/timeout$/,
  /^\/api\/requests\/[^/]+\/race$/,
  /^\/api\/windows\/[^/]+\/(close|open)$/,
];

function isPostPath(pathname) {
  return POST_PATHS.has(pathname) || POST_PATTERNS.some((re) => re.test(pathname));
}

function serveFile(res, file) {
  fs.readFile(file, (err, bytes) => {
    if (err) {
      sendJson(res, 404, {ok: false, reason: 'not-found'});
      return;
    }
    res.writeHead(200, {
      'content-type': MIME[path.extname(file)] ?? 'application/octet-stream',
      'cache-control': 'no-store',
    });
    res.end(bytes);
  });
}

export function createHostApp(options = {}) {
  const engine = new DialogBroker({windows: options.windows ?? DEFAULT_WINDOWS});

  let seq = 0;
  const nextSeq = () => ++seq;

  const clients = new Set();
  let lastAction = null;
  const timers = new Map(); // id -> {dueAt, handle}
  const dueAt = new Map(); // id -> wall-clock ms

  function clearTimer(id) {
    const timer = timers.get(id);
    if (timer) {
      clearTimeout(timer.handle);
      timers.delete(id);
    }
    dueAt.delete(id);
  }

  function clearAllTimers() {
    for (const timer of timers.values()) clearTimeout(timer.handle);
    timers.clear();
    dueAt.clear();
  }

  function fireTimeout(id) {
    const result = engine.timeout(id, nextSeq());
    clearTimer(id);
    lastAction = {
      type: result.applied ? 'timeout' : 'late-timeout',
      seq: result.seq,
      requestId: id,
      applied: result.applied,
      late: Boolean(result.late),
      winnerSeq: result.winnerSeq ?? null,
      terminal: result.terminal
        ? {kind: result.terminal.kind, seq: result.terminal.seq, confirmed: result.terminal.confirmed}
        : null,
      message: result.applied
        ? `请求 ${id} 超时，按事件序号 ${result.seq} 以 timeout 完成`
        : `迟到超时：请求 ${id} 已由序号 ${result.winnerSeq} 完成`,
    };
    scheduleTimeouts();
    broadcast();
    return result;
  }

  /** Start one wall-clock timer per open request that declares timeoutMs. */
  function scheduleTimeouts() {
    const state = engine.snapshot();
    for (const req of state.requests) {
      if (req.terminal || req.status !== 'open' || !req.timeoutMs) {
        clearTimer(req.id);
        continue;
      }
      if (timers.has(req.id)) continue;
      const start = dueAt.get(req.id) ?? Date.now();
      dueAt.set(req.id, start);
      const delay = Math.max(0, start + req.timeoutMs - Date.now());
      timers.set(req.id, {
        dueAt: start + req.timeoutMs,
        handle: setTimeout(() => fireTimeout(req.id), delay),
      });
    }
  }

  function publicState() {
    const snap = engine.snapshot();
    const pending = snap.requests.filter((r) => !r.terminal);
    return {
      ...snap,
      lastAction,
      scenarioOrder: SCENARIO_ORDER,
      requestQueue: pending.map((r) => ({
        id: r.id,
        windowId: r.windowId,
        windowName: r.windowName,
        title: r.title,
        status: r.status,
        parentId: r.parentId,
        depth: r.depth,
        arrival: r.arrival,
        waitOn: r.waitOn,
      })),
      timers: pending
        .filter((r) => r.timeoutMs && r.status === 'open')
        .map((r) => ({id: r.id, timeoutMs: r.timeoutMs, dueAt: (timers.get(r.id)?.dueAt ?? null)})),
    };
  }

  function broadcast() {
    const payload = `event: state\ndata: ${JSON.stringify(publicState())}\n\n`;
    for (const res of clients) {
      try {
        res.write(payload);
      } catch {
        clients.delete(res);
      }
    }
  }

  function afterAction(extra = {}) {
    scheduleTimeouts();
    broadcast();
    return extra;
  }

  function methodNotAllowed(res, allowed) {
    res.writeHead(405, {allow: allowed, 'content-type': 'application/json; charset=utf-8'});
    res.end(JSON.stringify({ok: false, reason: 'method-not-allowed'}));
  }

  function resetState() {
    clearAllTimers();
    engine.reset(nextSeq());
    lastAction = {type: 'reset', seq: engine.lastSeq, message: '状态已重置，事件序号继续单调递增'};
  }

  function runScenarioOnServer(name) {
    if (!SCENARIO_ORDER.includes(name)) {
      return {ok: false, status: 404, reason: 'unknown-scenario'};
    }
    clearAllTimers();
    engine.reset(nextSeq());
    const result = runScenario(name, engine);
    seq = Math.max(seq, engine.lastSeq);
    lastAction = {
      type: 'scenario',
      seq: engine.lastSeq,
      scenario: name,
      message: `已运行演示“${result.title}”`,
      assertions: result.assertions,
      detail: result.detail,
    };
    scheduleTimeouts();
    broadcast();
    return {
      ok: true,
      scenario: name,
      title: result.title,
      steps: result.steps,
      assertions: result.assertions,
      detail: result.detail,
      state: publicState(),
    };
  }

  async function handle(req, res) {
    const url = new URL(req.url, `http://${req.headers.host ?? 'localhost'}`);
    const pathname = url.pathname;

    if (req.method === 'GET' && pathname === '/api/stream') {
      res.writeHead(200, {
        'content-type': 'text/event-stream; charset=utf-8',
        'cache-control': 'no-store',
        connection: 'keep-alive',
        'x-accel-buffering': 'no',
      });
      res.write('retry: 1000\n\n');
      res.write(`event: state\ndata: ${JSON.stringify(publicState())}\n\n`);
      clients.add(res);
      const heartbeat = setInterval(() => {
        try {
          res.write(': ping\n\n');
        } catch {
          clients.delete(res);
        }
      }, 15000);
      req.on('close', () => {
        clearInterval(heartbeat);
        clients.delete(res);
      });
      return;
    }

    if (req.method === 'GET' && pathname === '/api/state') {
      sendJson(res, 200, publicState());
      return;
    }

    if (req.method === 'GET' && pathname === '/api/scenarios') {
      sendJson(res, 200, {ok: true, scenarios: SCENARIO_ORDER});
      return;
    }

    if (pathname === '/' || pathname === '/index.html') {
      if (req.method !== 'GET') return methodNotAllowed(res, 'GET');
      serveFile(res, path.join(PUBLIC_DIR, 'index.html'));
      return;
    }

    if (req.method === 'GET' && /^\/(app\.js|view\.js|styles\.css)$/.test(pathname)) {
      serveFile(res, path.join(PUBLIC_DIR, pathname.slice(1)));
      return;
    }

    if (!isPostPath(pathname)) return sendJson(res, 404, {ok: false, reason: 'not-found'});
    if (req.method !== 'POST') return methodNotAllowed(res, 'POST');

    let body;
    try {
      body = await readJson(req);
    } catch (error) {
      sendJson(res, error.status ?? 400, {ok: false, reason: error.message});
      return;
    }

    if (pathname === '/api/reset') {
      resetState();
      afterAction();
      sendJson(res, 200, {ok: true, seq: engine.lastSeq, state: publicState()});
      return;
    }

    const scenarioMatch = pathname.match(/^\/api\/scenarios\/([^/]+)$/);
    if (scenarioMatch) {
      let name;
      try {
        name = decodeURIComponent(scenarioMatch[1]);
      } catch {
        sendJson(res, 400, {ok: false, reason: 'bad-scenario-name'});
        return;
      }
      const result = runScenarioOnServer(name);
      sendJson(res, result.ok ? 200 : result.status, result);
      return;
    }

    if (pathname === '/api/requests') {
      const result = engine.enqueue(body, nextSeq());
      lastAction = {
        type: result.ok ? 'create' : 'create-rejected',
        seq: result.seq,
        requestId: body?.id ?? result.request?.id ?? null,
        message: result.ok
          ? `创建请求 ${result.request.id}（${result.request.status}）`
          : `创建请求被拒绝：${result.reason}`,
      };
      afterAction();
      sendJson(res, result.ok ? 200 : 400, {ok: result.ok, result, state: publicState()});
      return;
    }

    const draftMatch = pathname.match(/^\/api\/requests\/([^/]+)\/draft$/);
    if (draftMatch) {
      const id = decodeURIComponent(draftMatch[1]);
      const result = engine.setDraft(id, body?.draft, nextSeq());
      if (!result.ok) {
        lastAction = {
          type: 'draft-rejected',
          seq: result.seq,
          requestId: id,
          reason: result.reason,
          message: result.reason === 'request-already-settled'
            ? `请求 ${id} 已由序号 ${result.winnerSeq} 完成，草稿不再写入`
            : `草稿写入被拒绝：${result.reason}`,
        };
      }
      afterAction();
      sendJson(res, result.ok ? 200 : 400, {ok: result.ok, result});
      return;
    }

    const clickMatch = pathname.match(/^\/api\/requests\/([^/]+)\/click$/);
    if (clickMatch) {
      const id = decodeURIComponent(clickMatch[1]);
      const action = body?.action;
      if (!['confirm', 'cancel'].includes(action)) {
        sendJson(res, 400, {ok: false, reason: 'action must be confirm or cancel'});
        return;
      }
      const result = engine.settle(id, action, nextSeq());
      const blockedByChild = result.reason === 'child-still-open';
      lastAction = {
        type: result.applied ? `click-${action}` : blockedByChild ? 'child-blocked' : 'late-click',
        seq: result.seq,
        requestId: id,
        applied: result.applied,
        late: Boolean(result.late),
        winnerSeq: result.winnerSeq ?? null,
        message: result.applied
          ? `请求 ${id} 以序号 ${result.seq} 提交结果 ${action}`
          : blockedByChild
            ? `父框 ${id} 暂不能继续：子框 ${result.childId} 仍打开`
            : `迟到点击被忽略：请求 ${id} 已由序号 ${result.winnerSeq} 完成（${result.terminal?.kind}）`,
      };
      afterAction();
      sendJson(res, blockedByChild ? 409 : 200, {
        ok: result.ok,
        applied: result.applied,
        result,
        state: publicState(),
      });
      return;
    }

    const timeoutMatch = pathname.match(/^\/api\/requests\/([^/]+)\/timeout$/);
    if (timeoutMatch) {
      const id = decodeURIComponent(timeoutMatch[1]);
      const result = engine.timeout(id, nextSeq());
      lastAction = {
        type: result.applied ? 'timeout' : 'late-timeout',
        seq: result.seq,
        requestId: id,
        applied: result.applied,
        late: Boolean(result.late),
        winnerSeq: result.winnerSeq ?? null,
        message: result.applied
          ? `请求 ${id} 超时，以序号 ${result.seq} 完成`
          : `迟到超时：请求 ${id} 已由序号 ${result.winnerSeq} 完成`,
      };
      clearTimer(id);
      afterAction();
      sendJson(res, 200, {ok: result.ok, applied: result.applied, result});
      return;
    }

    const raceMatch = pathname.match(/^\/api\/requests\/([^/]+)\/race$/);
    if (raceMatch) {
      const id = decodeURIComponent(raceMatch[1]);
      const order = body?.order === 'click-first' ? 'click-first' : 'timeout-first';
      const clickAction = body?.click === 'cancel' ? 'cancel' : 'confirm';
      let first;
      let second;
      if (order === 'timeout-first') {
        first = engine.timeout(id, nextSeq());
        second = engine.settle(id, clickAction, nextSeq());
      } else {
        first = engine.settle(id, clickAction, nextSeq());
        second = engine.timeout(id, nextSeq());
      }
      lastAction = {
        type: 'race',
        seq: second.seq,
        requestId: id,
        order,
        message: `同时到达演示（${order}）：序号 ${first.seq} 先提交 ${
          first.applied ? first.terminal.kind : '无'
        }，序号 ${second.seq} 的 ${second.applied ? second.terminal.kind : '事件'} 被忽略`,
      };
      clearTimer(id);
      afterAction();
      sendJson(res, 200, {ok: true, order, first, second, state: publicState()});
      return;
    }

    const waitMatch = pathname.match(/^\/api\/waits$/);
    if (waitMatch && pathname === '/api/waits') {
      if (!body?.from || !body?.to) {
        sendJson(res, 400, {ok: false, reason: 'from and to are required'});
        return;
      }
      const result = engine.wait(body.from, body.to, nextSeq());
      lastAction = {
        type: result.ok ? 'wait' : result.reason === 'cycle' ? 'cycle-rejected' : 'wait-rejected',
        seq: result.seq,
        requestId: body.from,
        targetId: body.to,
        applied: result.ok,
        cycle: result.cycle ?? null,
        message: result.ok
          ? `登记等待边 ${body.from}→${body.to}`
          : result.reason === 'cycle'
            ? `拒绝等待 ${body.from}→${body.to}：完整环路 ${result.cycle.display}`
            : `等待被拒绝：${result.reason}`,
      };
      afterAction();
      sendJson(res, result.ok ? 200 : 409, {ok: result.ok, result, state: publicState()});
      return;
    }

    const windowMatch = pathname.match(/^\/api\/windows\/([^/]+)\/(close|open)$/);
    if (windowMatch) {
      const windowId = decodeURIComponent(windowMatch[1]);
      const verb = windowMatch[2];
      const result =
        verb === 'close'
          ? engine.closeWindow(windowId, nextSeq())
          : engine.reopenWindow(windowId, nextSeq());
      if (!result.ok) {
        lastAction = {
          type: `${verb}-window-rejected`,
          seq: result.seq,
          message: `${verb === 'close' ? '关闭' : '打开'}窗口 ${windowId} 被拒绝：${result.reason}`,
        };
      } else {
        lastAction = {
          type: verb === 'close' ? 'close-window' : 'open-window',
          seq: result.seq,
          message:
            verb === 'close'
              ? `窗口 ${windowId} 已关闭；只取消它拥有的请求：${result.cancelledRequestIds.join('、') || '无'}`
              : `窗口 ${windowId} 已重新打开`,
        };
      }
      afterAction();
      sendJson(res, result.ok ? 200 : 400, {ok: result.ok, result});
      return;
    }

    sendJson(res, 404, {ok: false, reason: 'not-found'});
  }

  const server = http.createServer((req, res) => {
    handle(req, res).catch((error) => {
      if (!res.headersSent) sendJson(res, 500, {ok: false, reason: error.message});
      else res.destroy();
    });
  });

  function close() {
    return new Promise((done) => {
      clearAllTimers();
      for (const res of clients) {
        try {
          res.end();
        } catch {
          /* already gone */
        }
      }
      clients.clear();
      server.close(() => done());
      server.closeAllConnections?.();
    });
  }

  return {
    engine,
    state: publicState,
    server,
    close,
    /**
     * Bind the HTTP server. Failures are reported to the caller so a
     * sandbox without local-port permission can fall back to `request()`,
     * which drives the exact same handler without any socket.
     */
    listen(port = 0, host = '127.0.0.1') {
      return new Promise((resolve, reject) => {
        server.once('error', reject);
        server.listen(port, host, () => {
          server.off('error', reject);
          const address = server.address();
          resolve({baseUrl: `http://${host}:${address.port}`, port: address.port});
        });
      });
    },
    /** In-process HTTP request: same router, same engine, no network socket. */
    async request(method, path, payload) {
      let status = 200;
      let headers = {};
      let bodyText = '';
      const headersMap = {};
      let finished;
      const done = new Promise((resolve) => {
        finished = resolve;
      });
      const res = {
        headersSent: false,
        setHeader(name, value) {
          headersMap[name.toLowerCase()] = value;
        },
        writeHead(code, values = {}) {
          status = code;
          headers = {...headersMap, ...values};
          res.headersSent = true;
        },
        end(chunk) {
          if (chunk !== undefined) bodyText += chunk;
          finished();
        },
        write(chunk) {
          bodyText += chunk;
        },
        destroy() {
          finished();
        },
      };
      // Feed the JSON body the way a real request stream does.
      const raw = JSON.stringify(payload ?? {});
      const listeners = {};
      const bodyReq = {
        method,
        url: path,
        headers: {host: 'in-process.test', 'content-type': 'application/json'},
        on(name, fn) {
          listeners[name] = fn;
          return bodyReq;
        },
      };
      const handlePromise = handle(bodyReq, res).catch((error) => {
        if (!res.headersSent) {
          status = 500;
          bodyText = JSON.stringify({ok: false, reason: error.message});
          finished();
        } else {
          finished();
        }
      });
      await new Promise((r) => setImmediate(r));
      if (listeners.data) listeners.data(Buffer.from(raw));
      if (listeners.end) listeners.end();
      if (path === '/api/stream') {
        // SSE keeps the response open forever; a real browser consumes it
        // incrementally. In-process we snapshot what was written so far, then
        // signal "client disconnected" so the heartbeat is cleared.
        await Promise.race([handlePromise, new Promise((r) => setTimeout(r, 25))]);
        if (listeners.close) listeners.close();
        clients.delete(res);
      } else {
        // Static files finish asynchronously, so wait for res.end().
        await Promise.race([done, new Promise((r) => setTimeout(r, 5000))]);
      }
      let json = null;
      try {
        json = JSON.parse(bodyText);
      } catch {
        json = bodyText;
      }
      return {status, headers, json, text: bodyText};
    },
  };
}

/** Start a listening server (used by the CLI and browser demo). */
export async function startServer(options = {}) {
  const app = createHostApp(options);
  const {baseUrl, port} = await app.listen(options.port ?? 0, options.host ?? '127.0.0.1');
  return {...app, baseUrl, port};
}


function describeStartError(error) {
  if (error.code === 'EPERM' || error.code === 'EACCES') {
    return (
      '无法绑定本地端口（' + error.code + '）。这通常是沙箱/策略禁止本地监听，' +
      '不是应用逻辑错误。请在允许本地端口的终端里重新运行：node server.mjs 4173'
    );
  }
  if (error.code === 'EADDRINUSE') {
    return `端口已被占用（EADDRINUSE）：${error.message}。换一个端口，例如 node server.mjs 4180`;
  }
  return `启动失败：${error.message}`;
}

const isMain =
  process.argv[1] && pathToFileURL(path.resolve(process.argv[1])).href === import.meta.url;
if (isMain) {
  const portArg = Number(process.argv[2] ?? process.env.PORT ?? 4173);
  const port = Number.isFinite(portArg) && portArg >= 0 ? portArg : 4173;
  startServer({port})
    .then(({baseUrl}) => {
      console.log(`HOST_DIALOG_BROKER_READY ${baseUrl}`);
      console.log('在两个浏览器窗口中打开同一 URL（或一个窗口内并排查看两个应用窗口）。');
    })
    .catch((error) => {
      console.error(describeStartError(error));
      process.exitCode = 1;
    });
}
