// 零依赖 Node.js 本地资源服务：只服务随包文件，不代理任何远端数据。
// 路由：/ -> public/index.html；/page.js、/shared-worker.js、/data/* 来自 public/；
//       /src/* 来自 src/（浏览器页面直接复用与测试相同的生命周期模块）。
import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const root = path.dirname(fileURLToPath(import.meta.url));
const publicDir = path.join(root, 'public');
const srcDir = path.join(root, 'src');
const PORT = Number(process.env.PORT || 5173);

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.svg': 'image/svg+xml',
};

function resolveUrl(urlPath) {
  const clean = decodeURIComponent(urlPath.split('?')[0]);
  if (clean === '/') return { dir: publicDir, file: path.join(publicDir, 'index.html') };
  if (clean.startsWith('/src/')) {
    return { dir: srcDir, file: path.join(srcDir, clean.slice('/src/'.length)) };
  }
  return { dir: publicDir, file: path.join(publicDir, clean) };
}

export function handleRequest(req, res) {
  if (req.url === '/health') {
    res.writeHead(200, { 'content-type': 'application/json' });
    res.end(JSON.stringify({ ok: true, offline: true }));
    return;
  }
  const { dir, file } = resolveUrl(req.url);
  // 防目录穿越：规范化后必须仍在允许的静态目录内
  if (!file.startsWith(dir + path.sep)) {
    res.writeHead(403);
    res.end('forbidden');
    return;
  }
  fs.readFile(file, (err, data) => {
    if (err) {
      res.writeHead(404, { 'content-type': 'text/plain; charset=utf-8' });
      res.end('404 资源不存在: ' + req.url);
      return;
    }
    res.writeHead(200, {
      'content-type': MIME[path.extname(file)] || 'application/octet-stream',
      // SharedWorker 要求同源；本服务只监听本地回环
      'cache-control': 'no-store',
    });
    res.end(data);
  });
}

export function createServer() {
  return http.createServer(handleRequest);
}

// 仅在直接执行本文件时监听端口（被测试导入时不绑定端口）。
if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  createServer().listen(PORT, '127.0.0.1', () => {
    console.log(`离线教材演示服务已启动: http://127.0.0.1:${PORT}/ （只提供本地随包资源）`);
  });
}
