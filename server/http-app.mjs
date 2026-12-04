// 本地 HTTP 表现层：把 ExtensionHost 的能力暴露为本机 JSON 接口与静态页面。
// 仅使用 Node 标准库（node:http / node:fs / node:url），不接入任何在线服务。
import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import {fileURLToPath, pathToFileURL} from 'node:url';
import {ExtensionHost, LOCAL_EXTENSIONS} from './host.mjs';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const PUBLIC_DIR = path.resolve(__dirname, '../public');
const PORT = Number(process.env.PORT || 8080);

const MIME = {'.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8'};

export function sendJson(res, status, body) {
  const data = JSON.stringify(body);
  res.writeHead(status, {'content-type': 'application/json; charset=utf-8', 'content-length': Buffer.byteLength(data)});
  res.end(data);
}

async function readJson(req) {
  const chunks = [];
  for await (const chunk of req) chunks.push(chunk);
  if (chunks.length === 0) return {};
  try { return JSON.parse(Buffer.concat(chunks).toString('utf8')); }
  catch { throw Object.assign(new Error('请求体不是合法 JSON'), {status: 400}); }
}

// 导出请求处理器，便于在不监听端口的情况下做进程内验证。
export function createRequestHandler(host) {
  return async function handler(req, res) {
    const url = new URL(req.url, `http://${req.headers.host || 'localhost'}`);
    try {
      // —— 静态页面 ——
      if (req.method === 'GET' && (url.pathname === '/' || url.pathname === '/index.html')) {
        const data = fs.readFileSync(path.join(PUBLIC_DIR, 'index.html'));
        res.writeHead(200, {'content-type': MIME['.html'], 'content-length': data.length});
        return res.end(data);
      }
      if (req.method === 'GET' && url.pathname === '/app.js') {
        const data = fs.readFileSync(path.join(PUBLIC_DIR, 'app.js'));
        res.writeHead(200, {'content-type': MIME['.js'], 'content-length': data.length});
        return res.end(data);
      }

      // —— JSON API ——
      if (url.pathname === '/api/state' && req.method === 'GET') {
        return sendJson(res, 200, {ok: true, state: host.snapshot(), targets: LOCAL_EXTENSIONS});
      }

      if (url.pathname === '/api/invoke' && req.method === 'POST') {
        const body = await readJson(req);
        const value = Number(body.value);
        if (!Number.isInteger(value)) throw Object.assign(new Error('只接受整数输入'), {status: 400});
        const {callId, result} = host.invoke({value, holdMs: Number(body.holdMs) || 0});
        const settled = await result;
        return sendJson(res, 200, {ok: true, callId, ...settled});
      }

      if (url.pathname === '/api/invoke-async' && req.method === 'POST') {
        // 发起后立即返回 callId，调用保持活动状态，供“排空/手动释放”演示。
        const body = await readJson(req);
        const value = Number(body.value);
        if (!Number.isInteger(value)) throw Object.assign(new Error('只接受整数输入'), {status: 400});
        const {callId, result} = host.invoke({value, holdMs: Number(body.holdMs) || 20000});
        // 该接口只返回 callId，调用结果由后续轮询/释放观察；挂兜底处理器避免关闭时出现未处理拒绝。
        result.catch(() => {});
        return sendJson(res, 200, {ok: true, callId});
      }

      if (url.pathname === '/api/release' && req.method === 'POST') {
        const body = await readJson(req);
        const released = await host.releaseCall(String(body.callId || ''));
        return sendJson(res, 200, {ok: released});
      }

      if (url.pathname === '/api/upgrade' && req.method === 'POST') {
        const body = await readJson(req);
        const result = await host.upgrade(String(body.target || 'v2'), {
          timeoutMs: Number(body.timeoutMs) || 10000,
          options: {forceMigrationFailure: !!body.failMigration}
        });
        return sendJson(res, 200, result);
      }

      if (url.pathname === '/api/cancel-upgrade' && req.method === 'POST') {
        return sendJson(res, 200, host.cancelUpgrade());
      }

      if (url.pathname === '/api/event' && req.method === 'POST') {
        const body = await readJson(req);
        const delivered = host.emitDocumentEvent(
          String(body.eventName || 'document:saved'), {at: Date.now(), ...(body.payload || {})});
        return sendJson(res, 200, {ok: true, delivered});
      }

      if (url.pathname === '/api/command' && req.method === 'POST') {
        const body = await readJson(req);
        const result = await host.invokeCommand(String(body.name || 'extension.ping'), body.payload || {});
        return sendJson(res, 200, result);
      }

      if (url.pathname === '/api/late-timer' && req.method === 'POST') {
        return sendJson(res, 200, {ok: true, verdict: host.simulateLateTimer()});
      }

      sendJson(res, 404, {ok: false, reason: 'not-found'});
    } catch (err) {
      sendJson(res, err.status || 500, {ok: false, reason: err.message});
    }
  };
}

// 直接运行本文件（或 server/main.mjs）时才启动 HTTP 服务；被 import 时不监听端口。
const invokedDirectly = process.argv[1] && (
  import.meta.url === pathToFileURL(process.argv[1]).href ||
  process.argv[1].endsWith('server/main.mjs')
);
if (invokedDirectly) {
  const host = new ExtensionHost();
  await host.start('v1');
  const server = http.createServer(createRequestHandler(host));
  server.on('error', (err) => {
    if (err.code === 'EADDRINUSE') console.error(`端口 ${PORT} 已被占用，可用 PORT=xxxx node server/main.mjs 指定其他端口`);
    else console.error('HTTP 服务错误：', err.message);
    process.exit(1);
  });
  server.listen(PORT, '127.0.0.1', () => {
    console.log(`热替换演示已启动: http://127.0.0.1:${PORT}`);
    console.log('按 Ctrl+C 退出。');
  });

  const shutdown = async () => {
    await host.close().catch(() => {});
    server.close(() => process.exit(0));
    setTimeout(() => process.exit(0), 1000).unref();
  };
  process.on('SIGINT', shutdown);
  process.on('SIGTERM', shutdown);
}
