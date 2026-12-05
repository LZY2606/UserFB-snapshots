import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import {fileURLToPath} from 'node:url';
import {Workspace, LANGUAGES} from '../core/workspace.mjs';
import {SEED_MESSAGES} from '../core/seed.mjs';
import {parseMessage, planRename} from '../core/message-syntax.mjs';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(HERE, '..');
const PUBLIC_DIR = path.join(ROOT, 'public');
const DEFAULT_DATA_DIR = path.join(ROOT, 'data');
const DEFAULT_PORT = Number(process.env.PORT || 4173);
const DEFAULT_HOST = process.env.HOST || '127.0.0.1';

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.txt': 'text/plain; charset=utf-8',
};

function sendJson(res, status, body) {
  const payload = JSON.stringify(body);
  res.writeHead(status, {
    'content-type': 'application/json; charset=utf-8',
    'content-length': Buffer.byteLength(payload),
    'cache-control': 'no-store',
  });
  res.end(payload);
}

function sendError(res, error) {
  const status = Number.isInteger(error.status) ? error.status : 500;
  sendJson(res, status, {
    ok: false,
    code: error.code || 'server-error',
    message: error.message || '服务器错误',
    ...(error.failures ? {failures: error.failures} : {}),
    ...(error.currentRevision !== undefined ? {currentRevision: error.currentRevision} : {}),
  });
}

async function readJsonBody(req) {
  const chunks = [];
  let size = 0;
  for await (const chunk of req) {
    size += chunk.length;
    if (size > 2 * 1024 * 1024) {
      const error = new Error('请求体过大');
      error.status = 413;
      error.code = 'body-too-large';
      throw error;
    }
    chunks.push(chunk);
  }
  if (chunks.length === 0) return {};
  try {
    return JSON.parse(Buffer.concat(chunks).toString('utf8'));
  } catch {
    const error = new Error('请求体不是合法 JSON');
    error.status = 400;
    error.code = 'invalid-json';
    throw error;
  }
}

function serveStatic(res, urlPath) {
  let baseDir = PUBLIC_DIR;
  let relative = urlPath === '/' || urlPath === '' ? 'index.html' : urlPath.slice(1);
  // The browser uses the exact same parser module as the server; serving that
  // one file from core/ avoids keeping a duplicated copy in sync.
  if (relative === 'core/message-syntax.mjs') {
    baseDir = path.join(ROOT, 'core');
    relative = 'message-syntax.mjs';
  }
  if (relative.includes('..') || relative.startsWith('/') || relative.startsWith('.')) {
    res.writeHead(400);
    res.end('bad path');
    return;
  }
  const file = path.join(baseDir, relative);
  fs.stat(file, (error, stat) => {
    if (error || !stat.isFile()) {
      res.writeHead(404, {'content-type': 'text/plain; charset=utf-8'});
      res.end('not found');
      return;
    }
    const ext = path.extname(file).toLowerCase();
    res.writeHead(200, {
      'content-type': MIME[ext] || 'application/octet-stream',
      'content-length': stat.size,
      'cache-control': 'no-store',
    });
    fs.createReadStream(file).pipe(res);
  });
}

function decodeSegment(segment) {
  try {
    return decodeURIComponent(segment);
  } catch {
    const error = new Error('URL 编码不合法');
    error.status = 400;
    error.code = 'invalid-encoding';
    throw error;
  }
}

/**
 * Stateless rename preview. Uses the same parse/plan functions as the commit
 * path, so preview and apply cannot drift apart.
 */
export function previewRename(body) {
  const {from, to, languages} = body;
  if (!languages || typeof languages !== 'object') {
    throw Object.assign(new Error('需要两个语言的工作文本'), {
      status: 400,
      code: 'missing-languages',
    });
  }
  const results = {};
  for (const language of Object.keys(LANGUAGES)) {
    const text = languages[language];
    if (typeof text !== 'string') {
      throw Object.assign(new Error(`${language} 文本必须是字符串`), {
        status: 400,
        code: 'invalid-text',
      });
    }
    const parsed = parseMessage(text, {locale: LANGUAGES[language].locale});
    if (!parsed.valid) {
      results[language] = {ok: false, reason: 'invalid-syntax', errors: parsed.errors, affected: []};
      continue;
    }
    const plan = planRename(parsed, from, to);
    results[language] = {
      ok: plan.ok,
      reason: plan.ok ? null : plan.reason,
      message: plan.ok ? null : plan.message,
      affected: plan.affected,
      targetReferences: plan.targetReferences || [],
      before: text,
      after: plan.ok ? plan.text : text,
    };
  }
  return {from, to, languages: results};
}

function buildRoutes(workspace) {
  return [
    {
      method: 'GET',
      pattern: /^\/api\/messages$/,
      handler: () => ({ok: true, messages: workspace.listMessages()}),
    },
    {
      method: 'GET',
      pattern: /^\/api\/messages\/([^/]+)$/,
      handler: (match) => ({ok: true, message: workspace.get(decodeSegment(match[1]))}),
    },
    {
      method: 'PUT',
      pattern: /^\/api\/messages\/([^/]+)\/draft\/([^/]+)$/,
      handler: async (match, req) => {
        const body = await readJsonBody(req);
        return {
          ok: true,
          ...workspace.saveDraft(
            decodeSegment(match[1]),
            decodeSegment(match[2]),
            body.text,
            body.fromRevision === undefined ? null : body.fromRevision,
          ),
        };
      },
    },
    {
      method: 'DELETE',
      pattern: /^\/api\/messages\/([^/]+)\/draft\/([^/]+)$/,
      handler: async (match) => ({
        ok: true,
        ...workspace.discardDraft(decodeSegment(match[1]), decodeSegment(match[2])),
      }),
    },
    {
      method: 'POST',
      pattern: /^\/api\/messages\/([^/]+)\/rename$/,
      handler: async (match, req) => {
        const body = await readJsonBody(req);
        return {
          ok: true,
          ...workspace.rename(decodeSegment(match[1]), body.from, body.to, body.languages),
        };
      },
    },
    {
      method: 'POST',
      pattern: /^\/api\/messages\/([^/]+)\/submit$/,
      handler: async (match, req) => {
        const body = await readJsonBody(req);
        return {ok: true, ...workspace.submit(decodeSegment(match[1]), body.languages)};
      },
    },
    {
      method: 'POST',
      pattern: /^\/api\/messages\/([^/]+)\/undo$/,
      handler: async (match) => ({
        ok: true,
        ...workspace.undo(decodeSegment(match[1])),
      }),
    },
    {
      method: 'POST',
      pattern: /^\/api\/rename-preview$/,
      handler: async (match, req) => ({ok: true, ...previewRename(await readJsonBody(req))}),
    },
  ];
}

export function createApp({dataDir = DEFAULT_DATA_DIR, seed = true} = {}) {
  const workspace = new Workspace(dataDir);
  if (seed) workspace.ensureSeeded(SEED_MESSAGES);
  const routes = buildRoutes(workspace);
  const server = http.createServer((req, res) => {
    let url;
    try {
      url = new URL(req.url, `http://${req.headers.host || 'localhost'}`);
    } catch {
      res.writeHead(400);
      res.end('bad request');
      return;
    }

    if (!url.pathname.startsWith('/api/')) {
      serveStatic(res, url.pathname);
      return;
    }

    const route = routes.find(
      (candidate) => candidate.method === req.method && candidate.pattern.test(url.pathname),
    );
    if (!route) {
      sendJson(res, 404, {ok: false, code: 'not-found', message: '接口不存在'});
      return;
    }

    const match = route.pattern.exec(url.pathname);
    Promise.resolve(route.handler(match, req))
      .then((body) => sendJson(res, 200, body))
      .catch((error) => sendError(res, error));
  });
  return {server, workspace, dataDir};
}

export function startServer({port = DEFAULT_PORT, host = DEFAULT_HOST, dataDir, seed = true} = {}) {
  const app = createApp({dataDir, seed});
  return new Promise((resolve, reject) => {
    const onError = (error) => reject(error);
    app.server.once('error', onError);
    app.server.listen(port, host, () => {
      app.server.off('error', onError);
      const address = app.server.address();
      resolve({
        ...app,
        port: address.port,
        url: `http://${host}:${address.port}/`,
        close: () => new Promise((done) => app.server.close(done)),
      });
    });
  });
}

const isMain = process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
if (isMain) {
  startServer()
    .then(({url, dataDir}) => {
      console.log(`Message editor running at ${url}`);
      console.log(`Data directory: ${dataDir}`);
    })
    .catch((error) => {
      if (error.code === 'EPERM') {
        console.error(
          '无法监听本地端口（EPERM）：当前沙箱禁止本地端口绑定。请在允许本地监听的终端直接运行 `npm start`。',
        );
      } else if (error.code === 'EADDRINUSE') {
        console.error(`端口 ${DEFAULT_PORT} 已被占用，可用 PORT=... npm start 换一个端口。`);
      } else {
        console.error(error);
      }
      process.exitCode = 1;
    });
}
