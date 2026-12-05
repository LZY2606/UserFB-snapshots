// 受控程序宿主 + 静态页面服务。
//
// 用法：node src/host/server.mjs [--port 4310] [--host 127.0.0.1]
//
// 只做两件事：
//  1. 把 public/ 下的静态文件发给浏览器（白名单扩展名、拒绝路径穿越）；
//  2. 接收固定的 JSON 指令（pause / resume / expand / evaluate / apply / release），
//     转发给 InspectionHost。没有上传、没有 eval、没有动态执行。
//
// 浏览器只是树形检查器；对象和 getter 都在 Node 进程里。

import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import {fileURLToPath} from 'node:url';
import {InspectionHost} from './session.mjs';

const here = path.dirname(fileURLToPath(import.meta.url));
const publicDir = path.join(here, '..', '..', 'public');

const STATIC_FILES = new Map([
  ['/', 'index.html'],
  ['/index.html', 'index.html'],
  ['/app.js', 'app.js'],
  ['/style.css', 'style.css'],
]);

const ALLOWED_METHODS = new Set(['pause', 'resume', 'roots', 'expand', 'evaluate', 'pending', 'apply', 'release', 'metrics', 'history']);

function args(argv) {
  const out = {port: 4310, host: '127.0.0.1', help: false};
  for (let i = 0; i < argv.length; i++) {
    if (argv[i] === '--port') out.port = Number(argv[++i]);
    else if (argv[i] === '--host') out.host = argv[++i];
    else if (argv[i] === '--help' || argv[i] === '-h') out.help = true;
  }
  return out;
}

function sendJson(res, status, payload) {
  const body = JSON.stringify(payload);
  res.writeHead(status, {
    'content-type': 'application/json; charset=utf-8',
    'cache-control': 'no-store',
    'x-content-type-options': 'nosniff',
  });
  res.end(body);
}

function sendFile(res, name) {
  const file = path.join(publicDir, name);
  let data;
  try {
    data = fs.readFileSync(file);
  } catch {
    res.writeHead(404, {'content-type': 'text/plain; charset=utf-8'});
    res.end('not found');
    return;
  }
  const types = {'.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8', '.css': 'text/css; charset=utf-8'};
  res.writeHead(200, {
    'content-type': types[path.extname(file)] || 'application/octet-stream',
    'cache-control': 'no-store',
    'x-content-type-options': 'nosniff',
    'content-security-policy': "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; connect-src 'self'",
  });
  res.end(data);
}

/**
 * 校验请求形状。任何参数都只是数字、字符串或布尔，绝不把对象交给宿主
 * 之外的求值路径。
 */
function sanitizeParams(raw) {
  const out = {};
  if (!raw || typeof raw !== 'object') return out;
  const allowed = {
    handle: 'number',
    key: 'string',
    fromHandle: 'number',
    requestId: 'string',
    replyId: 'number',
    pauseId: 'string',
    includeInherited: 'boolean',
    scope: 'string',
    ancestors: 'array',
  };
  for (const [name, type] of Object.entries(allowed)) {
    if (!(name in raw)) continue;
    const value = raw[name];
    if (type === 'array') {
      if (Array.isArray(value) && value.every((item) => typeof item === 'number')) out[name] = value.slice(0, 64);
    } else if (type === 'number') {
      if (typeof value === 'number' && Number.isFinite(value)) out[name] = value;
    } else if (type === 'string') {
      if (typeof value === 'string' && value.length <= 512) out[name] = value;
    } else if (type === 'boolean') {
      if (typeof value === 'boolean') out[name] = value;
    }
  }
  return out;
}

export function createHandler({host = new InspectionHost(), hostname = '127.0.0.1'} = {}) {
  return (req, res) => {
    const url = new URL(req.url || '/', `http://${hostname}`);
    if (req.method === 'GET' && STATIC_FILES.has(url.pathname)) {
      sendFile(res, STATIC_FILES.get(url.pathname));
      return;
    }
    if (req.method === 'GET' && url.pathname === '/api/state') {
      sendJson(res, 200, {
        ok: true,
        pauseId: host.pause ? host.pause.pauseId : null,
        generation: host.generation,
        roots: host.pause && !host.pause.settled ? host.pause.rootList() : [],
      });
      return;
    }
    if (req.method === 'POST' && url.pathname === '/api') {
      let chunks = [];
      let size = 0;
      req.on('data', (chunk) => {
        size += chunk.length;
        if (size > 65536) {
          req.destroy();
          return;
        }
        chunks.push(chunk);
      });
      req.on('end', () => {
        let payload;
        try {
          payload = JSON.parse(Buffer.concat(chunks).toString('utf8'));
        } catch {
          sendJson(res, 400, {ok: false, error: 'bad-json'});
          return;
        }
        const method = payload && payload.method;
        if (typeof method !== 'string' || !ALLOWED_METHODS.has(method)) {
          sendJson(res, 400, {ok: false, error: 'unknown-method'});
          return;
        }
        const params = sanitizeParams(payload.params);
        if (method === 'expand' && params.includeInherited === undefined) params.includeInherited = false;
        try {
          const response = host.request(method, params);
          sendJson(res, 200, response);
        } catch (err) {
          // 宿主异常也只回传错误描述，不把栈交给页面执行。
          sendJson(res, 500, {ok: false, error: 'host-error', message: String(err && err.message)});
        }
      });
      return;
    }
    res.writeHead(404, {'content-type': 'text/plain; charset=utf-8'});
    res.end('not found');
  };
}

export function createServer({host = new InspectionHost(), hostname = '127.0.0.1'} = {}) {
  return http.createServer(createHandler({host, hostname}));
}

if (process.argv[1] && process.argv[1].endsWith('server.mjs')) {
  const opts = args(process.argv.slice(2));
  if (opts.help) {
    console.log('用法：node src/host/server.mjs [--port 4310] [--host 127.0.0.1]');
    process.exit(0);
  }
  const host = new InspectionHost();
  const server = createServer({host, hostname: opts.host});
  server.on('error', (error) => {
    if (error && error.code === 'EPERM') {
      console.error(`无法监听 ${opts.host}:${opts.port}（EPERM）：当前沙箱禁止本地端口绑定。`);
      console.error('可以改用进程内入口：node src/host/cli.mjs demo 或 node test/ui-walkthrough.mjs；');
      console.error('或在允许本地端口的终端中运行本命令，再按 README 的浏览器步骤操作。');
    } else {
      console.error(`启动失败：${error && error.message}`);
    }
    process.exit(1);
  });
  server.listen(opts.port, opts.host, () => {
    const address = server.address();
    const port = typeof address === 'object' && address ? address.port : opts.port;
    console.log(`对象检查器已启动：http://${opts.host}:${port}/`);
    console.log('浏览器打开上面的地址；Ctrl+C 结束。');
  });
  const shutdown = () => server.close(() => process.exit(0));
  process.on('SIGINT', shutdown);
  process.on('SIGTERM', shutdown);
}
