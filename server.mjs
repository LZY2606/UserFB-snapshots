// 本地静态页面服务器：只负责把 web/ 与 src/ 的静态文件发给浏览器。
// 刻意不提供任何写接口——前端删除 IndexedDB 全部在浏览器内用原生 API 完成，
// 后端永远收不到、也无法执行“删除浏览器数据”的请求。
//
// 启动：node server.mjs （默认 127.0.0.1:8080，可用 PORT 覆盖）

import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const ROOT = path.dirname(fileURLToPath(import.meta.url));
const PORT = Number(process.env.PORT) || 8080;
const HOST = process.env.HOST || '127.0.0.1';

const MIME = new Map([
  ['.html', 'text/html; charset=utf-8'],
  ['.js', 'text/javascript; charset=utf-8'],
  ['.mjs', 'text/javascript; charset=utf-8'],
  ['.css', 'text/css; charset=utf-8'],
  ['.json', 'application/json; charset=utf-8'],
  ['.svg', 'image/svg+xml'],
  ['.png', 'image/png'],
  ['.ico', 'image/x-icon'],
  ['.md', 'text/markdown; charset=utf-8'],
]);

function send(res, status, body, headers = {}) {
  res.writeHead(status, { 'Cache-Control': 'no-store', ...headers });
  res.end(body);
}

// 导出处理函数，便于在禁止端口绑定的环境里不监听端口也能做路由测试。
export function handleRequest(req, res) {
  const url = new URL(req.url, `http://${req.headers.host || HOST}`);

  // 只允许只读方法；任何 POST/DELETE 等都明确拒绝，从协议层面保证后端不碰浏览器数据。
  if (req.method !== 'GET' && req.method !== 'HEAD') {
    return send(res, 405, 'Method Not Allowed', { Allow: 'GET, HEAD' });
  }
  if (url.pathname === '/') {
    res.writeHead(302, { Location: '/web/index.html' });
    return res.end();
  }

  // 路径规整并阻止目录穿越：解析后的真实路径必须仍在项目根目录内。
  const rel = decodeURIComponent(url.pathname).replace(/^\/+/, '');
  const filePath = path.normalize(path.join(ROOT, rel));
  if (!filePath.startsWith(ROOT + path.sep) && filePath !== ROOT) {
    return send(res, 403, 'Forbidden');
  }

  fs.stat(filePath, (err, stat) => {
    if (err || !stat.isFile()) return send(res, 404, 'Not Found');
    const type = MIME.get(path.extname(filePath).toLowerCase()) || 'application/octet-stream';
    res.writeHead(200, {
      'Content-Type': type,
      'Content-Length': stat.size,
      'Cache-Control': 'no-store',
    });
    if (req.method === 'HEAD') return res.end();
    fs.createReadStream(filePath).pipe(res);
  });

  // 访问日志：可以直观看到全部是静态 GET，没有任何删除类请求。
  console.log(`${new Date().toISOString()} ${req.method} ${url.pathname}`);
}

export function createApp() {
  return http.createServer(handleRequest);
}

// 仅在被直接执行时监听端口；被测试 import 时不绑定端口。
if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const server = createApp();
  server.on('error', (error) => {
    if (error.code === 'EADDRINUSE') {
      console.error(`端口 ${PORT} 已被占用，可用 PORT=其它端口 node server.mjs 重试。`);
    } else {
      console.error('服务器启动失败：', error.message);
    }
    process.exit(1);
  });
  server.listen(PORT, HOST, () => {
    console.log(`存储检查器已启动： http://${HOST}:${PORT}/web/index.html`);
    console.log('服务器仅提供静态文件，不包含任何删除浏览器数据的接口。');
  });
}
