// Local HTTP server for the notification center. Standard library only.
//
// Importing this module never binds a port; `startServer()` does. Tests can
// drive `handleRequest()` directly, and the browser UI uses the same JSON
// API that the CLI server exposes on 127.0.0.1.

import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import {execFileSync} from 'node:child_process';
import {createHmac, timingSafeEqual} from 'node:crypto';
import {Ledger} from './domain.js';

const ROOT = path.resolve(import.meta.dirname, '..');
const PUBLIC = path.join(ROOT, 'public');
const SCRIPT = path.join(ROOT, 'scripts', 'emit-events.mjs');

const DEFAULT_ORIGIN = 1_700_000_000_000;
const BATCH_SECRET = 'local-notify-center-undo';

// Undo tokens are opaque to the UI: base64url(JSON) + "." + hmac. The
// server can therefore refuse a forged token instead of restoring members
// the user never cleared. A real client still has to remember the token.
function signBatch(batch) {
  const payload = Buffer.from(JSON.stringify(batch)).toString('base64url');
  const mac = createHmac('sha256', BATCH_SECRET).update(payload).digest('base64url');
  return payload + '.' + mac;
}

function verifyBatch(token) {
  const [payload, mac] = String(token).split('.');
  if (!payload || !mac) throw new Error('malformed token');
  const expect = createHmac('sha256', BATCH_SECRET).update(payload).digest('base64url');
  if (mac.length !== expect.length || !timingSafeEqual(Buffer.from(mac), Buffer.from(expect))) {
    throw new Error('bad signature');
  }
  const batch = JSON.parse(Buffer.from(payload, 'base64url').toString('utf8'));
  if (!Array.isArray(batch.eventIds) || !Number.isFinite(batch.clearedAt) ||
      !Number.isFinite(batch.batchSeq)) throw new Error('bad batch');
  return batch;
}

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml'
};

export function createApp() {
  const ledger = new Ledger(DEFAULT_ORIGIN);
  let clockBase = DEFAULT_ORIGIN;   // real epoch time is not used
  let clockNow = DEFAULT_ORIGIN;

  function statePayload() {
    const view = ledger.view(clockNow);
    return {...view, clockNow, clockBase, pendingCount: ledger.latQueue.length};
  }

  function jsonErr(status, code, message, extra = {}) {
    return {status, body: {error: code, message, ...extra}};
  }

  // Every mutation is synchronous on purpose: the "version+expiry" check
  // happens in the same critical section as the effect. There is no await
  // between reading `now` and applying the action.
  function route(method, pathname, query, body) {
    if (method === 'GET' && pathname === '/api/state') {
      return {status: 200, body: statePayload()};
    }

    if (method === 'POST' && pathname === '/api/ingest') {
      const specs = Array.isArray(body.events) ? body.events : [body.event];
      if (!specs.length || specs.some(s => !s || typeof s !== 'object')) {
        return jsonErr(400, 'bad-events', 'events[] required');
      }
      const now = Number.isFinite(body.at) ? body.at : clockNow;
      const results = specs.map(s => ledger.ingest({...s, now}, {late: !!body.late}));
      return {status: 200, body: {ingested: results.length, results, state: statePayload()}};
    }

    // The demo panel's "load bundled script" action: run the actual
    // scripts/emit-events.mjs process and return its JSON. Events still pass
    // through the normal ingest route, so the served API has no hidden
    // producer.
    if (method === 'GET' && pathname === '/api/script-events') {
      const args = [];
      if (query.get('late') === '1') args.push('--late');
      if (query.has('at')) args.push('--at=' + Number(query.get('at')));
      if (query.has('index')) args.push(String(Number(query.get('index'))));
      try {
        const raw = execFileSync(process.execPath, [SCRIPT, ...args], {encoding: 'utf8', timeout: 10_000});
        return {status: 200, body: JSON.parse(raw)};
      } catch (err) {
        return jsonErr(500, 'script-failed', String(err.message || err));
      }
    }

    if (method === 'POST' && pathname === '/api/clock') {
      const advance = Number(body.advanceMs);
      if (Number.isFinite(advance) && advance !== 0) clockNow += advance;
      else if (Number.isFinite(body.now)) clockNow = Math.max(clockNow, body.now);
      const released = body.releaseLate ? ledger.releaseLate(clockNow) : null;
      return {status: 200, body: {clockNow, released, state: statePayload()}};
    }

    if (method === 'POST' && pathname === '/api/late/release') {
      const released = ledger.releaseLate(clockNow);
      return {status: 200, body: {released, state: statePayload()}};
    }

    if (method === 'POST' && pathname === '/api/read') {
      const eventIds = body.eventIds;
      if (!Array.isArray(eventIds) || eventIds.length === 0) {
        return jsonErr(400, 'bad-eventIds', 'eventIds[] required (the members seen at click time)');
      }
      const result = ledger.seenRead(eventIds, body.groupVersion, {source: 'ui'});
      return {status: 200, body: {...result, state: statePayload()}};
    }

    if (method === 'POST' && pathname === '/api/clear') {
      const eventIds = body.eventIds;
      if (!Array.isArray(eventIds) || eventIds.length === 0) {
        return jsonErr(400, 'bad-eventIds', 'eventIds[] required (the members seen at click time)');
      }
      const result = ledger.clear(eventIds, body.groupVersion, clockNow);
      const echoedIds = [...new Set(eventIds)];
      const groupId = body.groupId ?? null;
      // Signed undo token: the UI stores it verbatim; the server refuses a
      // token whose member list was edited.
      const token = signBatch({eventIds: echoedIds, clearedAt: result.clearedAt, batchSeq: result.batchSeq, groupId});
      const replyDelayMs = Number.isFinite(body.replyDelayMs) ? Math.min(body.replyDelayMs, 3000) : 0;
      return {
        status: 200,
        body: {
          changed: result.changed,
          batch: {eventIds: echoedIds, clearedAt: result.clearedAt, batchSeq: result.batchSeq, groupId},
          token,
          state: statePayload()
        },
        // The effect above is already committed. Only the HTTP confirmation
        // is delayed, modelling a slow reply while events keep arriving.
        replyDelayMs
      };
    }

    if (method === 'POST' && pathname === '/api/restore') {
      let batch;
      try {
        batch = verifyBatch(body.token);
      } catch {
        return jsonErr(400, 'bad-token', 'invalid restore token');
      }
      const result = ledger.restoreClear(batch, clockNow);
      return {status: 200, body: {restored: result.restored, skippedExpired: result.skippedExpired, state: statePayload()}};
    }

    if (method === 'POST' && pathname === '/api/toast/close') {
      if (typeof body.eventId !== 'string') return jsonErr(400, 'bad-eventId', 'eventId required');
      try {
        const result = ledger.closeToast(body.eventId);
        return {status: 200, body: {...result, state: statePayload()}};
      } catch (err) {
        return jsonErr(404, 'unknown-event', String(err.message || err));
      }
    }

    if (method === 'POST' && pathname === '/api/action') {
      const {actionId, eventId, version} = body;
      if (typeof actionId !== 'string' || typeof eventId !== 'string' || version === undefined) {
        return jsonErr(400, 'bad-action', 'actionId, eventId, version required');
      }
      const result = ledger.performAction({
        actionId, eventId, version, payload: body.payload,
        simulateLostReply: !!body.simulateLostReply
      }, clockNow);
      if (result.blocked) {
        return {status: 200, body: {blocked: result.blocked, state: statePayload()}};
      }
      if (result.lost) {
        // The effect and receipt are committed; the caller just does not see
        // the confirmation. Reported as a transport failure so a real client
        // retries with the same actionId.
        return {status: 502, body: {lost: true, actionId, state: statePayload()}};
      }
      return {status: 200, body: {...result, state: statePayload()}};
    }

    if (method === 'POST' && pathname === '/api/reset') {
      ledger.groups.clear();
      ledger.events.clear();
      ledger.receipts.clear();
      ledger.receiptOrder.length = 0;
      ledger.latQueue.length = 0;
      ledger.timeline.length = 0;
      ledger.actionCounts = {};
      ledger.lateReleased = 0;
      clockNow = DEFAULT_ORIGIN;
      return {status: 200, body: {state: statePayload()}};
    }

    // The control panel's action counter, exposed as a separate endpoint so
    // the UI can show it without re-rendering notification lists.
    if (method === 'GET' && pathname === '/api/actions') {
      return {status: 200, body: {actionCounts: ledger.actionCounts, lateReleased: ledger.lateReleased}};
    }

    return jsonErr(404, 'not-found', pathname);
  }

  function handleRequest(method, rawUrl, body = {}) {
    const url = new URL(rawUrl, 'http://127.0.0.1');
    return route(method, url.pathname, url.searchParams, body ?? {});
  }

  function serveStatic(pathname) {
    const rel = pathname === '/' ? '/index.html' : pathname;
    const file = path.normalize(path.join(PUBLIC, rel));
    if (!file.startsWith(PUBLIC)) return {status: 403, body: {error: 'forbidden'}};
    if (!fs.existsSync(file) || fs.statSync(file).isDirectory()) {
      return {status: 404, body: {error: 'not-found'}};
    }
    return {status: 200, raw: fs.readFileSync(file), type: MIME[path.extname(file)] || 'text/plain'};
  }

  // `createHttpServer()` returns an unbound http.Server so tests can attach
  // and exercise the real transport (including delayed replies) without
  // listening. `startServer()` binds it.
  function createHttpServer() {
    return http.createServer((req, res) => {
      const chunks = [];
      req.on('data', c => chunks.push(c));
      req.on('end', () => {
        let body = {};
        const text = Buffer.concat(chunks).toString('utf8');
        if (text) {
          try { body = JSON.parse(text); } catch {
            res.writeHead(400, {'content-type': 'application/json'});
            res.end(JSON.stringify({error: 'bad-json'}));
            return;
          }
        }
        let result;
        const url = new URL(req.url, 'http://127.0.0.1');
        if (req.method === 'GET' && !url.pathname.startsWith('/api/')) {
          result = serveStatic(url.pathname);
        } else {
          result = handleRequest(req.method, req.url, body);
        }
        const send = () => {
          res.writeHead(result.status, {
            'content-type': result.type || 'application/json; charset=utf-8',
            'cache-control': 'no-store'
          });
          res.end(result.raw ?? JSON.stringify(result.body));
        };
        if (result.replyDelayMs) setTimeout(send, result.replyDelayMs);
        else send();
      });
    });
  }

  const server = createHttpServer();

  return {ledger, server, handleRequest, createHttpServer, getClock: () => clockNow, statePayload};
}

export function startServer(port = Number(process.env.PORT) || 4173) {
  const app = createApp();
  app.server.on('error', err => {
    if (err && err.code === 'EPERM') {
      console.error('Cannot bind 127.0.0.1:' + port + ' (EPERM).');
      console.error('Local port binding is disabled in this sandbox.');
      console.error('Enable it with sandbox.network.allowLocalBinding: true in your settings,');
      console.error('or run this command from a terminal outside the sandbox:');
      console.error('  node src/server.mjs');
      process.exitCode = 2;
      return;
    }
    throw err;
  });
  app.server.listen(port, '127.0.0.1', () => {
    console.log(`Notification center: http://127.0.0.1:${app.server.address().port}/`);
  });
  return app;
}

if (process.argv[1] && path.resolve(process.argv[1]) === import.meta.filename) {
  startServer();
}
