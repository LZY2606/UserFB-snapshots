// 本地 HTTP 服务：只做协议/静态资源封装，业务规则全部在 src/store.mjs。
// 仅使用 Node 标准库；浏览器端只用原生 API（fetch / EventSource / crypto.randomUUID）。
import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { NotificationStore } from './store.mjs';
import { VirtualClock } from './clock.mjs';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const PUBLIC_DIR = path.join(__dirname, '..', 'public');
const PORT = Number(process.env.PORT || 8123);

const clock = new VirtualClock(Date.now());
export const store = new NotificationStore(clock);

// 演示用：让 completeOp 的服务回复延迟，便于在“等待服务回复”期间制造新事件
const config = { opDelayMs: 0 };
const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
};

const sseClients = new Set();
function broadcast() {
  const payload = `data: ${JSON.stringify(store.snapshot())}\n\n`;
  for (const res of sseClients) {
    try {
      res.write(payload);
    } catch {
      sseClients.delete(res);
    }
  }
}

function sendJson(res, status, body) {
  const buf = JSON.stringify(body);
  res.writeHead(status, {
    'content-type': 'application/json; charset=utf-8',
    'cache-control': 'no-store',
  });
  res.end(buf);
}

function readJson(req) {
  return new Promise((resolve, reject) => {
    let raw = '';
    req.on('data', (chunk) => {
      raw += chunk;
      if (raw.length > 1_048_576) reject(new Error('payload too large'));
    });
    req.on('end', () => {
      if (!raw) return resolve({});
      try {
        resolve(JSON.parse(raw));
      } catch (err) {
        reject(err);
      }
    });
    req.on('error', reject);
  });
}

async function handleApi(req, res, url) {
  const route = `${req.method} ${url.pathname}`;

  if (route === 'GET /api/state') return sendJson(res, 200, store.snapshot());

  if (route === 'GET /api/stream') {
    res.writeHead(200, {
      'content-type': 'text/event-stream',
      'cache-control': 'no-store',
      connection: 'keep-alive',
    });
    res.write(`data: ${JSON.stringify(store.snapshot())}\n\n`);
    sseClients.add(res);
    req.on('close', () => sseClients.delete(res));
    return;
  }

  const body = await readJson(req);

  switch (route) {
    case 'POST /api/events': {
      const list = Array.isArray(body) ? body : [body];
      const out = list.map((ev) => store.ingest(ev));
      broadcast();
      return sendJson(res, 200, { results: out });
    }
    case 'POST /api/clock/advance': {
      const ms = Number(body.ms);
      if (!Number.isFinite(ms) || ms < 0) return sendJson(res, 400, { error: 'bad ms' });
      const now = clock.advance(ms);
      broadcast();
      return sendJson(res, 200, { now, nowIso: new Date(now).toISOString() });
    }
    case 'POST /api/held/release': {
      const released = store.releaseHeld(Number.isFinite(body.limit) ? body.limit : Infinity);
      broadcast();
      return sendJson(res, 200, { released: released.map((e) => e.id) });
    }
    case 'POST /api/toast/dismiss': {
      const ok = store.dismissToast(String(body.eventId));
      broadcast();
      return sendJson(res, 200, { ok });
    }
    case 'POST /api/ops/begin': {
      if (!['read', 'clear'].includes(body.type)) return sendJson(res, 400, { error: 'bad type' });
      const result = store.beginOp(body.type, body.memberIds);
      broadcast();
      return sendJson(res, 200, result);
    }
    case 'POST /api/ops/complete': {
      const token = String(body.token);
      const finish = () => {
        // 模拟“确认回复丢失”：服务端已执行，但直接掐断连接、不回包
        if (req.headers['x-simulate-drop-reply']) {
          try {
            store.completeOp(token);
          } finally {
            broadcast();
            req.destroy();
          }
          return;
        }
        try {
          const result = store.completeOp(token);
          broadcast();
          sendJson(res, 200, result);
        } catch (err) {
          sendJson(res, 404, { error: err.message, code: err.code });
        }
      };
      if (config.opDelayMs > 0) setTimeout(finish, config.opDelayMs);
      else finish();
      return;
    }
    case 'POST /api/undo': {
      const result = store.undoLastClear();
      broadcast();
      return sendJson(res, 200, result);
    }
    case 'POST /api/action': {
      const drop = Boolean(req.headers['x-simulate-drop-reply']);
      try {
        const result = store.executeAction(body);
        broadcast();
        if (drop) {
          // 动作已执行且回执已落库，回复在传输层丢失
          req.destroy();
          return;
        }
        return sendJson(res, 200, result);
      } catch (err) {
        return sendJson(res, 400, { error: err.message });
      }
    }
    case 'POST /api/config': {
      if (Number.isFinite(body.opDelayMs) && body.opDelayMs >= 0) config.opDelayMs = body.opDelayMs;
      return sendJson(res, 200, { config });
    }
    case 'POST /api/reset': {
      const fresh = new NotificationStore(clock);
      store.events.clear();
      store.receipts.clear();
      store.pendingOps.clear();
      store.held.length = 0;
      store.undoBatches.length = 0;
      Object.assign(store.counters, fresh.counters);
      store.receiptSeq = 0;
      broadcast();
      return sendJson(res, 200, { ok: true });
    }
    default:
      return sendJson(res, 404, { error: 'not found', route });
  }
}

// 导出请求处理器：自动化冒烟测试可以在不绑定端口的情况下驱动完整 HTTP 层
export function createApp() {
  return http.createServer(async (req, res) => {
    const url = new URL(req.url, `http://${req.headers.host || 'localhost'}`);
    try {
      if (url.pathname.startsWith('/api/')) return await handleApi(req, res, url);

      let rel = decodeURIComponent(url.pathname);
      if (rel === '/') rel = '/index.html';
      const filePath = path.normalize(path.join(PUBLIC_DIR, rel));
      if (!filePath.startsWith(PUBLIC_DIR)) {
        res.writeHead(403);
        return res.end('forbidden');
      }
      fs.readFile(filePath, (err, data) => {
        if (err) {
          res.writeHead(404, { 'content-type': 'text/plain; charset=utf-8' });
          return res.end('not found');
        }
        res.writeHead(200, { 'content-type': MIME[path.extname(filePath)] || 'application/octet-stream' });
        res.end(data);
      });
    } catch (err) {
      sendJson(res, 500, { error: err.message });
    }
  });
}

// 仅在直接运行 node src/server.mjs 时监听端口；被测试导入时不绑定
const isDirectRun = process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
if (isDirectRun) {
  const server = createApp();
  server.listen(PORT, '127.0.0.1', () => {
    console.log(`通知中心本地服务已启动: http://127.0.0.1:${PORT}`);
    console.log('随包脚本示例: node scripts/emit-events.mjs --scenario demo');
  });
}
