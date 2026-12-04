// Test helper: builds and drives the real Go implementation over its stdio
// JSON protocol. No network port is required, so the checks run inside
// sandboxes where local binding is disabled.
import {spawn, execFileSync} from 'node:child_process';
import path from 'node:path';
import os from 'node:os';
import fs from 'node:fs';
import {fileURLToPath} from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
export const repoRoot = path.resolve(here, '..', '..');

export function buildDriver() {
  const bin = path.join(os.tmpdir(), 'onetimecred-driver');
  const env = {...process.env, GOTELEMETRY: 'off', GOFLAGS: process.env.GOFLAGS || ''};
  execFileSync('go', ['build', '-o', bin, './cmd/driver'], {
    cwd: repoRoot, env, stdio: ['ignore', 'pipe', 'pipe'],
  });
  if (!fs.existsSync(bin)) {
    throw new Error('driver binary was not built');
  }
  return bin;
}

export class Driver {
  constructor(bin) {
    this.proc = spawn(bin, [], {stdio: ['pipe', 'pipe', 'pipe']});
    this.pending = new Map();
    this.nextId = 1;
    this.buffer = '';
    this.closed = false;
    this.proc.stdout.setEncoding('utf8');
    this.proc.stdout.on('data', (chunk) => this.#onData(chunk));
    let stderr = '';
    this.proc.stderr.setEncoding('utf8');
    this.proc.stderr.on('data', (d) => { stderr += d; });
    this.proc.on('exit', (code) => {
      this.closed = true;
      const err = new Error('driver exited early (' + code + '): ' + stderr.slice(-500));
      for (const {reject, timer} of this.pending.values()) {
        clearTimeout(timer);
        reject(err);
      }
      this.pending.clear();
    });
  }

  #onData(chunk) {
    this.buffer += chunk;
    let nl;
    while ((nl = this.buffer.indexOf('\n')) >= 0) {
      const line = this.buffer.slice(0, nl).trim();
      this.buffer = this.buffer.slice(nl + 1);
      if (!line) continue;
      const msg = JSON.parse(line);
      const waiter = this.pending.get(msg.id);
      if (!waiter) continue; // dropped-reply requests have no waiter
      clearTimeout(waiter.timer);
      this.pending.delete(msg.id);
      if (msg.ok) waiter.resolve(msg.data);
      else waiter.reject(Object.assign(new Error(msg.error.message), msg.error));
    }
  }

  // Fire a request and return its promise plus the assigned id, so callers can
  // launch several requests concurrently and interleave admin operations.
  send(obj, opts = {}) {
    if (this.closed) throw new Error('driver is closed');
    const id = String(this.nextId++);
    const payload = {...obj, id};
    const promise = new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        reject(new Error('driver request ' + id + ' timed out: ' + obj.op));
      }, opts.timeoutMs ?? 10000);
      this.pending.set(id, {resolve, reject, timer});
    });
    this.proc.stdin.write(JSON.stringify(payload) + '\n');
    return {id, promise};
  }

  call(obj, opts) {
    return this.send(obj, opts).promise;
  }

  // For requests that must produce no reply at all (simulated response loss):
  // sends without registering a waiter and confirms no response line arrives.
  async callDropped(obj, quietMs = 200) {
    if (this.closed) throw new Error('driver is closed');
    const id = String(this.nextId++);
    this.proc.stdin.write(JSON.stringify({...obj, id, dropReply: true}) + '\n');
    await new Promise((r) => setTimeout(r, quietMs));
    if (this.pending.has(id)) throw new Error('dropped request unexpectedly got a waiter');
    return {dropped: true, id};
  }

  async close() {
    if (this.closed) return;
    this.proc.stdin.end();
    await new Promise((r) => this.proc.on('exit', r));
  }
}

export async function withDriver(fn) {
  const bin = buildDriver();
  const d = new Driver(bin);
  try {
    await fn(d);
  } finally {
    await d.close();
  }
}
