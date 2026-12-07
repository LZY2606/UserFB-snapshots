// 本地打印会话服务：静态控制台 + JSON API，只用 Node 标准库。
// 启动：node src/server.js  （PORT 环境变量可改端口，默认 8080）

import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { PrinterSimulator } from './printer.js';
import { SessionManager } from './manager.js';

const root = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
const publicDir = path.join(root, 'public');

const STATIC = {
  '/': ['index.html', 'text/html; charset=utf-8'],
  '/app.js': ['app.js', 'text/javascript; charset=utf-8'],
  '/style.css': ['style.css', 'text/css; charset=utf-8'],
};

function sessionDetail(s) {
  return {
    id: s.id,
    sheets: s.sheets,
    phase: s.phase,
    linkOnline: s.linkOnline,
    current: s.current,
    order: s.order(),
    sides: s.sides,
    counts: s.counts(),
    ledger: s.ledger,
  };
}

function readBody(req) {
  return new Promise((resolve, reject) => {
    let buf = '';
    req.on('data', (c) => {
      buf += c;
      if (buf.length > 1e6) reject(new Error('请求体过大'));
    });
    req.on('end', () => {
      if (!buf) return resolve({});
      try {
        resolve(JSON.parse(buf));
      } catch {
        reject(new Error('请求体不是合法 JSON'));
      }
    });
    req.on('error', reject);
  });
}

export function createApp({ printer, manager }) {
  return http.createServer(async (req, res) => {
  const url = new URL(req.url, 'http://localhost');
  const send = (code, obj) => {
    res.writeHead(code, { 'content-type': 'application/json; charset=utf-8' });
    res.end(JSON.stringify(obj));
  };
  try {
    if (url.pathname in STATIC && req.method === 'GET') {
      const [file, type] = STATIC[url.pathname];
      res.writeHead(200, { 'content-type': type });
      res.end(fs.readFileSync(path.join(publicDir, file)));
      return;
    }

    if (url.pathname === '/api/state' && req.method === 'GET') {
      send(200, { sessions: manager.list(), printer: printer.state() });
      return;
    }

    if (url.pathname === '/api/sessions' && req.method === 'POST') {
      const body = await readBody(req);
      const sheets = Array.isArray(body.sheets)
        ? body.sheets.map((x) => String(x).trim()).filter(Boolean)
        : [];
      if (!sheets.length) return send(400, { error: 'sheets 不能为空' });
      if (new Set(sheets).size !== sheets.length) return send(400, { error: '纸张ID不能重复' });
      const s = manager.create(sheets);
      send(200, { id: s.id });
      return;
    }

    let m = url.pathname.match(/^\/api\/sessions\/([^/]+)$/);
    if (m && req.method === 'GET') {
      const s = manager.get(decodeURIComponent(m[1]));
      if (!s) return send(404, { error: '会话不存在' });
      send(200, sessionDetail(s));
      return;
    }

    m = url.pathname.match(/^\/api\/sessions\/([^/]+)\/action$/);
    if (m && req.method === 'POST') {
      const s = manager.get(decodeURIComponent(m[1]));
      if (!s) return send(404, { error: '会话不存在' });
      const { action } = await readBody(req);
      if (action === 'start') s.start();
      else if (action === 'flip') s.flip();
      else if (action === 'continue') s.continue();
      else if (action === 'cancel') s.cancel();
      else return send(400, { error: `未知操作: ${action}` });
      send(200, sessionDetail(s));
      return;
    }

    m = url.pathname.match(/^\/api\/sessions\/([^/]+)\/resolve$/);
    if (m && req.method === 'POST') {
      const s = manager.get(decodeURIComponent(m[1]));
      if (!s) return send(404, { error: '会话不存在' });
      const { sheet, side, decision } = await readBody(req);
      s.resolveUncertain(sheet, side, decision);
      send(200, sessionDetail(s));
      return;
    }

    if (url.pathname === '/api/printer' && req.method === 'POST') {
      const body = await readBody(req);
      const { action, value, job } = body;
      if (action === 'pause') printer.pause();
      else if (action === 'resume') printer.resume();
      else if (action === 'disconnect') printer.disconnect();
      else if (action === 'reconnect') printer.reconnect();
      else if (action === 'lose-acks') printer.setLoseAcks(value);
      else if (action === 'hold-acks') printer.setHoldAcks(value);
      else if (action === 'flush-acks') printer.flushAcks();
      else if (action === 'emit-ack') printer.emitAck(job);
      else return send(400, { error: `未知打印机操作: ${action}` });
      send(200, printer.state());
      return;
    }

    send(404, { error: 'not found' });
  } catch (err) {
    send(400, { error: err.message });
  }
  });
}

const isMain = process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
if (isMain) {
  const dataDir = path.join(root, 'data');
  fs.mkdirSync(dataDir, { recursive: true });
  const printer = new PrinterSimulator();
  const manager = new SessionManager({ printer, filePath: path.join(dataDir, 'sessions.json') });
  const PORT = Number(process.env.PORT || 8080);
  createApp({ printer, manager }).listen(PORT, () => {
    console.log(`打印会话控制台: http://localhost:${PORT}/`);
  });
}
