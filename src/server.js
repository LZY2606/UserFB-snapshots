// Local HTTP server: JSON API + SSE + static console.  Standard library only.

import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import {fileURLToPath} from 'node:url';
import {OfficePrintApp} from './app.js';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const PUBLIC_DIR = path.join(HERE, '..', 'public');

const STATIC_TYPES = {
  '.html': 'text/html; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
};

function sendJson(res, status, body) {
  const text = JSON.stringify(body);
  res.writeHead(status, {
    'content-type': 'application/json; charset=utf-8',
    'cache-control': 'no-store',
    'content-length': Buffer.byteLength(text),
  });
  res.end(text);
}

function readBody(req) {
  return new Promise((resolve, reject) => {
    if (req.method === 'GET' || req.method === 'HEAD') return resolve({});
    let size = 0;
    const chunks = [];
    req.on('data', (chunk) => {
      size += chunk.length;
      if (size > 2 * 1024 * 1024) {
        reject(Object.assign(new Error('request body too large'), {status: 413}));
        req.destroy();
        return;
      }
      chunks.push(chunk);
    });
    req.on('end', () => {
      const raw = Buffer.concat(chunks).toString('utf8');
      if (!raw.trim()) return resolve({});
      try {
        resolve(JSON.parse(raw));
      } catch {
        reject(Object.assign(new Error('invalid JSON body'), {status: 400}));
      }
    });
    req.on('error', reject);
  });
}

function safeStaticPath(urlPath) {
  const clean = urlPath.replace(/^\/+/, '');
  if (clean.includes('..') || clean.includes('\0')) return null;
  const candidate = path.join(PUBLIC_DIR, clean);
  if (!candidate.startsWith(PUBLIC_DIR)) return null;
  return candidate;
}

function serveStatic(req, res, urlPath) {
  let relative = urlPath === '/' ? 'index.html' : urlPath.replace(/^\/+/, '');
  let file = safeStaticPath(relative);
  if (!file || !fs.existsSync(file) || !fs.statSync(file).isFile()) {
    res.writeHead(404, {'content-type': 'text/plain; charset=utf-8'});
    res.end('not found');
    return;
  }
  const type = STATIC_TYPES[path.extname(file)] || 'application/octet-stream';
  res.writeHead(200, {'content-type': type, 'cache-control': 'no-store'});
  fs.createReadStream(file).pipe(res);
}

export function createServer({dataDir = null, latencyMs = 700, persist = true} = {}) {
  const app = new OfficePrintApp({dataDir, latencyMs, persist});
  const clients = new Set();

  const server = http.createServer(async (req, res) => {
    const url = new URL(req.url, `http://${req.headers.host || 'localhost'}`);
    const {pathname} = url;
    const method = req.method || 'GET';

    try {
      if (pathname === '/api/state' && method === 'GET') {
        return sendJson(res, 200, app.getState());
      }

      if (pathname === '/api/events' && method === 'GET') {
        res.writeHead(200, {
          'content-type': 'text/event-stream; charset=utf-8',
          'cache-control': 'no-store',
          connection: 'keep-alive',
        });
        res.write(`retry: 1500\n\n`);
        res.write(`event: state\ndata: ${JSON.stringify(app.getState())}\n\n`);
        const client = {res};
        clients.add(client);
        req.on('close', () => clients.delete(client));
        return;
      }

      if (pathname === '/api/sessions' && method === 'GET') {
        return sendJson(res, 200, {sessions: app.getState().sessions});
      }

      if (pathname === '/api/sessions' && method === 'POST') {
        const body = await readBody(req);
        const session = app.createSession(body.sheets, {
          latencyMs: body.latencyMs ?? latencyMs,
          autoAck: body.autoAck !== false,
        });
        return sendJson(res, 201, {session: session.getView(), printer: app.getSessionBundle(session.id).printer});
      }

      const sessionMatch = pathname.match(/^\/api\/sessions\/([^/]+)$/);
      if (sessionMatch && method === 'GET') {
        const bundle = app.getSessionBundle(decodeURIComponent(sessionMatch[1]));
        if (!bundle) return sendJson(res, 404, {error: 'unknown session'});
        return sendJson(res, 200, bundle);
      }

      const actionMatch = pathname.match(/^\/api\/sessions\/([^/]+)\/([^/]+)$/);
      const printerMatch = pathname.match(/^\/api\/sessions\/([^/]+)\/printer\/([^/]+)$/);
      if (printerMatch && method === 'POST') {
        const id = decodeURIComponent(printerMatch[1]);
        const action = decodeURIComponent(printerMatch[2]);
        const body = await readBody(req);
        const result = app.printerAction(id, action, body);
        const bundle = app.getSessionBundle(id);
        return sendJson(res, 200, {result, ...bundle});
      }
      if (actionMatch && method === 'POST') {
        const id = decodeURIComponent(actionMatch[1]);
        const action = decodeURIComponent(actionMatch[2]);
        const body = await readBody(req);
        let result;
        switch (action) {
          case 'start':
            result = app.start(id);
            break;
          case 'send-next':
            result = app.sendNext(id);
            break;
          case 'flip':
            result = app.flip(id);
            break;
          case 'cancel':
            result = app.cancel(id);
            break;
          case 'disconnect':
            result = app.disconnect(id, body.reason || 'transport-lost');
            break;
          case 'reconnect':
            result = app.reconnect(id);
            break;
          case 'ack':
            result = app.ack(id, body);
            break;
          case 'resolve':
            result = app.resolve(id, body);
            break;
          default:
            return sendJson(res, 400, {error: `unknown action: ${action}`});
        }
        const bundle = app.getSessionBundle(id);
        return sendJson(res, 200, {result, ...bundle});
      }

      if (pathname.startsWith('/api/')) {
        return sendJson(res, 404, {error: 'unknown endpoint'});
      }

      if (method === 'GET' || method === 'HEAD') {
        return serveStatic(req, res, pathname);
      }
      return sendJson(res, 405, {error: 'method not allowed'});
    } catch (error) {
      const status = error.status || 500;
      if (status >= 500) console.error(error);
      return sendJson(res, status, {error: error.message});
    }
  });

  app.subscribe((state) => {
    const payload = `event: state\ndata: ${JSON.stringify(state)}\n\n`;
    for (const client of clients) {
      try {
        client.res.write(payload);
      } catch {
        clients.delete(client);
      }
    }
  });

  server.closeAll = () => {
    for (const client of clients) {
      try {
        client.res.end();
      } catch {
        // client already gone
      }
    }
    clients.clear();
    app.timersStop();
    app.persist();
    return new Promise((resolve) => server.close(resolve));
  };

  return {server, app, closeAll: server.closeAll};
}

const isMain = process.argv[1] && fileURLToPath(import.meta.url) === path.resolve(process.argv[1]);

if (isMain) {
  const args = process.argv.slice(2);
  const portArg = args.find((arg) => /^\d+$/.test(arg));
  const port = Number(portArg || process.env.PORT || 8787);
  const dataDir = process.env.PRINT_DATA_DIR || path.join(HERE, '..', 'data');
  const latencyMs = Number(process.env.PRINT_LATENCY_MS || 700);
  const instance = createServer({dataDir, latencyMs, persist: true});
  instance.server.on('error', (error) => {
    if (error.code === 'EADDRINUSE') {
      console.error(`port ${port} is already in use; pass another port, e.g. node src/server.js ${port + 1}`);
    } else if (error.code === 'EPERM') {
      console.error(`local port binding was refused (EPERM) for 127.0.0.1:${port}. ` +
        'The sandbox may need sandbox.network.allowLocalBinding=true.');
    } else {
      console.error(error);
    }
    process.exit(1);
  });
  instance.server.listen(port, '127.0.0.1', () => {
    console.log(`print session console: http://127.0.0.1:${port}`);
    console.log(`session data dir: ${dataDir}`);
  });
  const shutdown = async () => {
    await instance.closeAll();
    process.exit(0);
  };
  process.on('SIGINT', shutdown);
  process.on('SIGTERM', shutdown);
}
