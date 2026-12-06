// Transport-agnostic API for the dialog host. `createApi(host)` returns a
// handle() that both server.mjs (HTTP) and test/checks.mjs (in-process) use,
// so tests exercise the exact production request path without binding a port.

import {DialogHost} from './engine.mjs';
import {runDemo, demoCatalog} from './demos.mjs';

const MAX_BODY = 256 * 1024;

function json(status, body) {
  return {status, headers: {'content-type': 'application/json; charset=utf-8'}, body: JSON.stringify(body)};
}

function normalizeEvent(raw) {
  if (!raw || typeof raw !== 'object') throw new Error('event must be an object');
  const event = {...raw};
  delete event.seq; // the server alone assigns the arbitration sequence
  if (event.type === 'click-confirm') {
    event.type = 'click';
    event.kind = 'confirm';
  } else if (event.type === 'click-cancel') {
    event.type = 'click';
    event.kind = 'cancel';
  }
  return event;
}

export function createApi(host = new DialogHost()) {
  async function handle(method, path, body, rawBody) {
    if (rawBody && rawBody.length > MAX_BODY) {
      return json(413, {error: 'body too large'});
    }
    // Accept either a parsed object or a raw JSON string.
    if (typeof body === 'string' && body.length) {
      try {
        body = JSON.parse(body);
      } catch {
        return json(400, {error: 'invalid json'});
      }
    }

    if (method === 'GET' && path === '/api/health') {
      return json(200, {ok: true, seq: host.seq});
    }

    if (method === 'GET' && path === '/api/state') {
      return json(200, host.snapshot());
    }

    if (method === 'POST' && path === '/api/event') {
      if (!body || typeof body !== 'object') return json(400, {error: 'event required'});
      try {
        const event = normalizeEvent(body.event || body);
        const result = host.emit(event);
        return json(200, {result, state: host.snapshot()});
      } catch (err) {
        return json(400, {error: err.message});
      }
    }

    if (method === 'POST' && path === '/api/feed') {
      const events = Array.isArray(body?.events) ? body.events : null;
      if (!events) return json(400, {error: 'events array required'});
      try {
        const results = host.feed(events.map(normalizeEvent));
        return json(200, {results, state: host.snapshot()});
      } catch (err) {
        return json(400, {error: err.message});
      }
    }

    if (method === 'POST' && path === '/api/reset') {
      return json(200, host.reset());
    }

    if (method === 'GET' && path === '/api/demos') {
      return json(200, {demos: demoCatalog()});
    }

    if (method === 'POST' && path === '/api/demo') {
      const name = body?.name;
      try {
        const run = runDemo(String(name));
        return json(200, run);
      } catch (err) {
        return json(400, {error: err.message});
      }
    }

    return json(404, {error: 'not found'});
  }

  return {host, handle};
}
