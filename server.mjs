// Local Node.js server. All interaction happens over HTTP with the browser's
// own UI; no system-native dialog API is used anywhere.

import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import {fileURLToPath} from 'node:url';
import {DialogHost} from './src/engine.mjs';
import {createApi} from './src/app.mjs';

const ROOT = path.dirname(fileURLToPath(import.meta.url));
const STATIC = new Map([
  ['/', {file: 'public/index.html', type: 'text/html; charset=utf-8'}],
  ['/index.html', {file: 'public/index.html', type: 'text/html; charset=utf-8'}],
  ['/styles.css', {file: 'public/styles.css', type: 'text/css; charset=utf-8'}],
  ['/ui.js', {file: 'public/ui.js', type: 'text/javascript; charset=utf-8'}],
]);

function send(res, status, headers, body) {
  res.writeHead(status, {'cache-control': 'no-store', ...headers});
  res.end(body);
}

function serveStatic(res, entry) {
  const full = path.join(ROOT, entry.file);
  fs.readFile(full, (err, data) => {
    if (err) {
      send(res, 500, {'content-type': 'text/plain; charset=utf-8'}, `missing static file: ${entry.file}\n`);
      return;
    }
    send(res, 200, {'content-type': entry.type}, data);
  });
}

function readBody(req) {
  return new Promise((resolve, reject) => {
    const chunks = [];
    let size = 0;
    req.on('data', (chunk) => {
      size += chunk.length;
      if (size > 256 * 1024) {
        reject(new Error('body too large'));
        req.destroy();
        return;
      }
      chunks.push(chunk);
    });
    req.on('end', () => resolve(Buffer.concat(chunks)));
    req.on('error', reject);
  });
}

export function createServer(options = {}) {
  const host = options.host || new DialogHost({autoTimers: !!options.autoTimers});
  const api = createApi(host);

  const server = http.createServer(async (req, res) => {
    try {
      const url = new URL(req.url, 'http://127.0.0.1');
      const staticEntry = STATIC.get(url.pathname);
      if (staticEntry && req.method === 'GET') {
        serveStatic(res, staticEntry);
        return;
      }
      if (!url.pathname.startsWith('/api/')) {
        send(res, 404, {'content-type': 'text/plain; charset=utf-8'}, 'not found\n');
        return;
      }
      const raw = ['POST', 'PUT', 'PATCH'].includes(req.method) ? await readBody(req) : Buffer.alloc(0);
      const response = await api.handle(req.method, url.pathname, raw.toString('utf8'), raw);
      send(res, response.status, response.headers, response.body);
    } catch (err) {
      send(res, 500, {'content-type': 'application/json; charset=utf-8'}, JSON.stringify({error: err.message}));
    }
  });

  return {server, host, api};
}

const isMain = process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
if (isMain) {
  const port = Number(process.env.PORT || 8123);
  const {server} = createServer();
  server.listen(port, '127.0.0.1', () => {
    const addr = server.address();
    console.log(`宿主对话框代理已启动：http://127.0.0.1:${addr.port}/`);
    console.log('浏览器打开上述地址后，用页面上的演示按钮与两个应用窗口操作。');
  });
  server.on('error', (err) => {
    console.error(`启动失败：${err.message}`);
    if (err.code === 'EPERM') {
      console.error('本地端口绑定被沙箱禁止；请在允许本地端口的环境中运行，或按提示调整沙箱设置。');
    }
    process.exit(1);
  });
}
