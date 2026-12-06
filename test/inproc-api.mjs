// In-process HTTP harness: dispatches requests straight to the server's
// exported request handler, so the API contract can be exercised even in
// sandboxes where binding a local port is not permitted. No socket is opened.

import { Readable } from 'node:stream';
import { handleRequest } from '../server.mjs';

export async function callApi(method, path, body) {
  const raw = body == null ? '' : JSON.stringify(body);
  const req = Readable.from(raw ? [Buffer.from(raw)] : []);
  req.method = method;
  req.url = path;
  req.headers = { host: '127.0.0.1', ...(raw ? { 'content-type': 'application/json' } : {}) };

  let statusCode = 200;
  let headers = {};
  let payload = '';
  const res = {
    writeHead(code, h) {
      statusCode = code;
      headers = h || {};
    },
    end(chunk) {
      if (chunk !== undefined) payload += chunk.toString();
    },
    setHeader(name, value) {
      headers[name] = value;
    },
  };
  await handleRequest(req, res);
  let data = {};
  try {
    data = payload ? JSON.parse(payload) : {};
  } catch {
    data = { text: payload };
  }
  return { status: statusCode, headers, data };
}
