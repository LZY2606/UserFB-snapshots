// scripts/mock-checks-selftest.mjs — development-only runner that executes
// test/checks.mjs against an isomorphic in-memory mock of the Go API (with
// real work.bin writes). It exists to exercise checks.mjs without binding a
// TCP port; the authoritative entry is `node task_support/run-checks.mjs`
// against the real Go server.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import os from 'node:os';
import { fileURLToPath } from 'node:url';

const REPO = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const TMP = process.env.TMPDIR || os.tmpdir();
const DATA = path.join(TMP, 'checks-mock-data');
fs.rmSync(DATA, { recursive: true, force: true });
fs.mkdirSync(DATA, { recursive: true });
process.env.HEXEDIT_BASE_URL = 'http://mock.local';

const sessions = new Map();
let seq = 0;
const sample20 = () => Buffer.from([0x00, 0x7f, 0x80, 0xff, 0x46, 0x49, 0x52, 0x4d, 0x57, 0x41, 0x52, 0x45, 0x2d, 0x56, 0x31, 0x2e, 0x30, 0x2e, 0x30, 0x0a]);
function createSession(name, bytes) {
  const id = 'mock' + (++seq);
  const dir = path.join(DATA, 'sessions', id);
  fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(path.join(dir, 'work.bin'), bytes);
  const s = { id, name, bytes: Buffer.from(bytes), undo: [], dir };
  sessions.set(id, s);
  console.error('[mock] created', id, name, bytes.length, 'keys=', [...sessions.keys()].join(','));
  return s;
}
function persist(s) { fs.writeFileSync(path.join(s.dir, 'work.bin'), s.bytes); }
function dto(s) { return { id: s.id, name: s.name, size: s.bytes.length, rowWidth: 16, undoDepth: s.undo.length, createdAt: new Date().toISOString() }; }
function rows(s, start, count) {
  const totalRows = Math.ceil(s.bytes.length / 16);
  start = Math.max(0, start | 0); count = Math.min(256, count | 0 || 32);
  const end = Math.min(totalRows, start + count);
  const rowsOut = [];
  for (let i = start; i < end; i++) { const off = i * 16; rowsOut.push({ index: i, offset: off, bytes: [...s.bytes.subarray(off, Math.min(off + 16, s.bytes.length))] }); }
  return { size: s.bytes.length, rowWidth: 16, totalRows, start, count: rowsOut.length, rows: rowsOut };
}
function jsonRes(obj, status = 200) { return new Response(JSON.stringify(obj), { status, headers: { 'content-type': 'application/json; charset=utf-8' } }); }

function handle(url, init) {
  const u = new URL(url);
  const p = u.pathname;
  const method = (init?.method || 'GET').toUpperCase();
  const body = init?.body;
  const bodyBuf = body == null ? Buffer.alloc(0) : Buffer.isBuffer(body) ? body : Buffer.from(body instanceof Uint8Array ? body : String(body));
  console.error('[mock req]', method, p + (u.search || ''));
  if (p === '/api/health') return jsonRes({ ok: true, maxFileSize: 16 * 1024 * 1024, rowWidth: 16, dataDir: DATA });
  if (p === '/' || p === '/index.html') return new Response(fs.readFileSync(path.join(REPO, 'web', 'index.html')), { headers: { 'content-type': 'text/html' } });
  if (p === '/core.js') return new Response(fs.readFileSync(path.join(REPO, 'web', 'core.js')), { headers: { 'content-type': 'text/javascript' } });
  if (p === '/app.js') return new Response(fs.readFileSync(path.join(REPO, 'web', 'app.js')), { headers: { 'content-type': 'text/javascript' } });
  if (p === '/styles.css') return new Response(fs.readFileSync(path.join(REPO, 'web', 'styles.css')), { headers: { 'content-type': 'text/css' } });
  if (p === '/api/sessions/sample' && method === 'POST') {
    const kind = JSON.parse(bodyBuf.toString() || '{}').kind || 'firmware';
    const s = createSession(kind === 'large' ? 'firmware-16mib-pattern.bin' : 'firmware-sample.bin',
      kind === 'large' ? Buffer.alloc(16 * 1024 * 1024, 0x55) : sample20());
    return jsonRes(dto(s), 201);
  }
  if (p === '/api/sessions' && method === 'POST') {
    const name = u.searchParams.get('name') || 'firmware.bin';
    return jsonRes(dto(createSession(name, bodyBuf)), 201);
  }
  const m = p.match(/^\/api\/sessions\/([^/]+)(?:\/(rows|undo|byte|delete|download))?$/);
  if (m) {
    const s = sessions.get(m[1]);
    if (!s) { console.error('[mock] MISSING SESSION', m[1], 'keys=', [...sessions.keys()].join(',')); return jsonRes({ error: 'not found' }, 404); }
    const action = m[2];
    if (!action && method === 'GET') return jsonRes(dto(s));
    if (action === 'rows' && method === 'GET') return jsonRes(rows(s, Number(u.searchParams.get('start') || 0), Number(u.searchParams.get('count') || 32)));
    if (action === 'undo' && method === 'GET') return jsonRes({ depth: s.undo.length });
    if (action === 'download' && method === 'GET') return new Response(s.bytes, { headers: { 'content-type': 'application/octet-stream' } });
    const req = JSON.parse(bodyBuf.toString() || '{}');
    if (action === 'byte' && method === 'POST') {
      const { offset, value, mode = 'overwrite', selBefore = { start: offset, end: offset } } = req;
      let op;
      if (mode === 'insert') {
        s.bytes = Buffer.concat([s.bytes.subarray(0, offset), Buffer.from([value]), s.bytes.subarray(offset)]);
        op = { kind: 'byte', mode, offset, newByte: value, selBefore, selAfter: { start: offset + 1, end: offset + 1 } };
      } else if (offset < s.bytes.length) {
        const oldByte = s.bytes[offset]; s.bytes[offset] = value;
        op = { kind: 'byte', mode, offset, oldByte, newByte: value, selBefore, selAfter: { start: offset + 1, end: offset + 1 } };
      } else {
        s.bytes = Buffer.concat([s.bytes, Buffer.from([value])]);
        op = { kind: 'byte', mode, offset, appended: true, newByte: value, selBefore, selAfter: { start: offset + 1, end: offset + 1 } };
      }
      s.undo.push(op); persist(s);
      return jsonRes({ size: s.bytes.length, op });
    }
    if (action === 'delete' && method === 'POST') {
      const { start, end, selBefore } = req;
      const removed = Buffer.from(s.bytes.subarray(start, end));
      s.bytes = Buffer.concat([s.bytes.subarray(0, start), s.bytes.subarray(end)]);
      const op = { kind: 'delete', offset: start, removed: [...removed], selBefore: selBefore || { start, end }, selAfter: { start, end: start } };
      s.undo.push(op); persist(s);
      return jsonRes({ size: s.bytes.length, op });
    }
    if (action === 'undo' && method === 'POST') {
      const op = s.undo.pop() || null;
      if (op) {
        if (op.kind === 'byte') {
          if (op.mode === 'overwrite' && op.appended) s.bytes = s.bytes.subarray(0, op.offset);
          else if (op.mode === 'overwrite') s.bytes[op.offset] = op.oldByte;
          else s.bytes = Buffer.concat([s.bytes.subarray(0, op.offset), s.bytes.subarray(op.offset + 1)]);
        } else {
          const chunk = Buffer.from(op.removed);
          s.bytes = Buffer.concat([s.bytes.subarray(0, op.offset), chunk, s.bytes.subarray(op.offset)]);
        }
        persist(s);
      }
      return jsonRes({ size: s.bytes.length, op });
    }
  }
  return jsonRes({ error: 'mock 404 ' + p }, 404);
}
globalThis.fetch = async (url, init) => {
  const r = handle(String(url), init);
  if (String(url).includes('/api/sessions/sample')) {
    const clone = r.clone();
    console.error('[mock] sample response', r.status, (await clone.text()).slice(0, 300));
  }
  return r;
};

const mod = await import(path.join(REPO, 'test', 'checks.mjs'));
let total = 0;
for (const group of mod.checks) {
  let n = 0;
  const c = {
    equal(a, b, msg) { assert.deepEqual(a, b, msg); n++; total++; },
    ok(v, msg) { assert.ok(v, msg); n++; total++; },
  };
  console.log('--- group', group.name, '---');
  await group.run(c);
  console.log(`GROUP ${group.name} OK assertions=${n}`);
}
console.log('MOCK_RUNNER_ALL_GROUPS_OK total=' + total);
