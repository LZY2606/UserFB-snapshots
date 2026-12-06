/**
 * server.js —— 本地静态页面服务器（Node 标准库，零依赖）。
 *
 * 职责边界（安全要求）：
 *  - 只提供 public/ 下的检查器/写入标签页面与静态资源；
 *  - /healthz 仅返回进程存活信息，不接触浏览器存储；
 *  - 刻意不提供任何 IndexedDB / localStorage 删除或写入 API：
 *    浏览器数据的所有读写都由前端页面通过原生 IndexedDB 在用户本机完成。
 *
 * 启动：node server.js   （可选 PORT=8765 HOST=127.0.0.1）
 */

import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const ROOT = path.dirname(fileURLToPath(import.meta.url));
const PUBLIC_DIR = path.join(ROOT, 'public');
const PORT = Number(process.env.PORT || 8765);
const HOST = process.env.HOST || '127.0.0.1';

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.ico': 'image/x-icon',
  '.md': 'text/markdown; charset=utf-8',
  '.txt': 'text/plain; charset=utf-8',
};

/** 允许通过 HTTP 读取的仓库根文档（回放手册），其余根目录文件不暴露。 */
const ROOT_DOC_ALLOWLIST = new Set(['/REPLAY.md', '/README.md']);

const SECURITY_HEADERS = {
  'X-Content-Type-Options': 'nosniff',
  'X-Frame-Options': 'DENY',
  'Referrer-Policy': 'no-referrer',
  'Content-Security-Policy': [
    "default-src 'self'",
    "script-src 'self'",
    "style-src 'self' 'unsafe-inline'",
    "img-src 'self' data:",
    "connect-src 'self'",
    "frame-ancestors 'none'",
    'base-uri "none"',
    'form-action \'self\'',
  ].join('; '),
};

function sendFile(res, filePath, status = 200) {
  fs.readFile(filePath, (err, data) => {
    if (err) {
      res.writeHead(404, { ...SECURITY_HEADERS, 'Content-Type': 'text/plain; charset=utf-8' });
      res.end('404 Not Found');
      return;
    }
    const ext = path.extname(filePath).toLowerCase();
    res.writeHead(status, {
      ...SECURITY_HEADERS,
      'Content-Type': MIME[ext] || 'application/octet-stream',
      'Content-Length': data.length,
      'Cache-Control': 'no-store',
    });
    res.end(data);
  });
}

function sendJson(res, status, payload) {
  const body = JSON.stringify(payload);
  res.writeHead(status, {
    ...SECURITY_HEADERS,
    'Content-Type': 'application/json; charset=utf-8',
    'Content-Length': Buffer.byteLength(body),
    'Cache-Control': 'no-store',
  });
  res.end(body);
}

/** 创建 HTTP 应用服务器（不监听），便于测试与复用。 */
export function createAppServer() {
  const server = http.createServer((req, res) => {
  const started = Date.now();
  let pathname;
  try {
    pathname = new URL(req.url, `http://${req.headers.host || `${HOST}:${PORT}`}`).pathname;
  } catch {
    sendJson(res, 400, { error: 'bad request url' });
    return;
  }
  const decoded = decodeURIComponent(pathname);

  // 本服务器不接受任何会改动浏览器数据的方法/路径。
  if (req.method !== 'GET' && req.method !== 'HEAD') {
    sendJson(res, 405, {
      error: 'method not allowed',
      note: '该服务器只提供静态页面；IndexedDB 数据由浏览器原生 API 在前端本地操作，后端没有删除接口。',
    });
    logRequest(req.method, decoded, 405, started);
    return;
  }

  if (decoded === '/healthz') {
    sendJson(res, 200, {
      ok: true,
      service: 'idb-session-clear-inspector',
      time: new Date().toISOString(),
      idbDeleteEndpoint: null,
    });
    logRequest(req.method, decoded, 200, started);
    return;
  }

  if (decoded === '/favicon.ico') {
    res.writeHead(204, SECURITY_HEADERS);
    res.end();
    return;
  }

  // 仓库根的回放手册/说明（白名单）。
  if (ROOT_DOC_ALLOWLIST.has(decoded)) {
    sendFile(res, path.join(ROOT, decoded));
    logRequest(req.method, decoded, 200, started);
    return;
  }

  // 静态资源：映射到 public/，并做目录穿越防护。
  let rel = decoded === '/' ? '/index.html' : decoded;
  const target = path.normalize(path.join(PUBLIC_DIR, rel));
  if (target !== PUBLIC_DIR && !target.startsWith(PUBLIC_DIR + path.sep)) {
    sendJson(res, 403, { error: 'forbidden path' });
    logRequest(req.method, decoded, 403, started);
    return;
  }

  fs.stat(target, (err, stat) => {
    if (err || !stat.isFile()) {
      res.writeHead(404, { ...SECURITY_HEADERS, 'Content-Type': 'text/plain; charset=utf-8' });
      res.end('404 Not Found: ' + decoded);
      logRequest(req.method, decoded, 404, started);
      return;
    }
    sendFile(res, target);
    logRequest(req.method, decoded, 200, started);
  });
  });

  server.on('clientError', (err, socket) => {
    console.error('[server] clientError:', err.message);
    try {
      socket.end('HTTP/1.1 400 Bad Request\r\n\r\n');
    } catch {
      /* ignore */
    }
  });

  return server;
}

function logRequest(method, urlPath, status, started) {
  const ms = Date.now() - started;
  console.log(`[server] ${method} ${urlPath} -> ${status} (${ms}ms)`);
}

const isMain = process.argv[1] && import.meta.url === pathToFileURL(path.resolve(process.argv[1])).href;

if (isMain) {
  const server = createAppServer();
  server.listen(PORT, HOST, () => {
    console.log('────────────────────────────────────────────────────────');
    console.log('  浏览器存储检查器（本地静态服务，无数据删除 API）');
    console.log(`  检查器页面 : http://${HOST}:${PORT}/`);
    console.log(`  写入标签页 : http://${HOST}:${PORT}/writer.html`);
    console.log(`  回放手册   : http://${HOST}:${PORT}/REPLAY.md`);
    console.log(`  健康检查   : http://${HOST}:${PORT}/healthz`);
    console.log('  按 Ctrl+C 停止');
    console.log('────────────────────────────────────────────────────────');
  });

  process.on('SIGINT', () => {
    console.log('\n[server] 收到 SIGINT，关闭中…');
    server.close(() => process.exit(0));
    setTimeout(() => process.exit(0), 1000).unref();
  });
}
