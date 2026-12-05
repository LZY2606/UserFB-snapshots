// 离线静态服务器：只用 node:http / node:fs / node:path，不接账号、不代理外发。
// 仅服务本仓库 web/ 与 src/ 目录下的文件。
import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.join(here, '..');
const WEB_ROOT = path.join(root, 'web');
const SRC_ROOT = path.join(root, 'src');
const PORT = Number(process.env.PORT || 8127);

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
};

function safeResolve(base, urlPath) {
  const decoded = decodeURIComponent(urlPath.split('?')[0]);
  const target = path.normalize(path.join(base, decoded));
  if (target !== base && !target.startsWith(base + path.sep)) return null;
  return target;
}

const server = http.createServer((req, res) => {
  let urlPath = req.url === '/' ? '/index.html' : req.url;
  let filePath = safeResolve(WEB_ROOT, urlPath);
  if (filePath && fs.existsSync(filePath) && fs.statSync(filePath).isFile()) {
    return serve(filePath, res);
  }
  // 浏览器页面以 /src/... 引用同一份核心模块。
  if (urlPath.startsWith('/src/')) {
    const srcFile = safeResolve(SRC_ROOT, urlPath.slice('/src/'.length));
    if (srcFile && fs.existsSync(srcFile) && fs.statSync(srcFile).isFile()) {
      return serve(srcFile, res);
    }
  }
  res.writeHead(404, { 'Content-Type': 'text/plain; charset=utf-8' });
  res.end('Not found');
});

function serve(filePath, res) {
  fs.readFile(filePath, (err, data) => {
    if (err) {
      res.writeHead(500, { 'Content-Type': 'text/plain; charset=utf-8' });
      return res.end('Read error');
    }
    res.writeHead(200, {
      'Content-Type': MIME[path.extname(filePath)] || 'application/octet-stream',
      'Cache-Control': 'no-store',
    });
    res.end(data);
  });
}

server.listen(PORT, '127.0.0.1', () => {
  console.log(`离线草稿构建器: http://127.0.0.1:${PORT}/  (Ctrl+C 退出，不发送任何邮件)`);
});
