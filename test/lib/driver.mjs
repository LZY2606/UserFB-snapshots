// Real-implementation drivers for test/checks.mjs.
//
// HttpDriver spawns the compiled Go service and talks to it over TCP — the
// same process the browser uses.
//
// HarnessDriver spawns test/harness, a small Go program that drives the very
// same internal/server.Handler through httptest over newline-JSON on stdio.
// It exists for environments where local socket binding is disabled (the
// agent sandbox reports EPERM on listen); the production HTTP path is used
// automatically whenever a free loopback port can be bound.
import { spawn, spawnSync } from 'node:child_process';
import net from 'node:net';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

export const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');

function buildEnv() {
  return {
    ...process.env,
    GOCACHE: process.env.GOCACHE || path.join(os.tmpdir(), 'flowplayer-gocache'),
    GOTMPDIR: process.env.TMPDIR || os.tmpdir(),
    GOTELEMETRY: 'off',
  };
}

function buildBinary(target) {
  const bin = path.join(fs.mkdtempSync(path.join(os.tmpdir(), 'flowcheck-build-')), 'flowplayer-bin');
  const r = spawnSync('go', ['build', '-o', bin, target], {
    cwd: repoRoot,
    env: buildEnv(),
    encoding: 'utf8',
    timeout: 150000,
  });
  if (r.status !== 0) {
    throw new Error('go build ' + target + ' failed:\n' + (r.stderr || '') + (r.stdout || ''));
  }
  return bin;
}

let mainBinPromise = null;
function mainBinary() {
  if (!mainBinPromise) mainBinPromise = Promise.resolve(buildBinary('.'));
  return mainBinPromise;
}

let harnessBinPromise = null;
function harnessBinary() {
  if (!harnessBinPromise) harnessBinPromise = Promise.resolve(buildBinary('./test/harness'));
  return harnessBinPromise;
}

function probeFreePort() {
  return new Promise(resolve => {
    const srv = net.createServer();
    srv.on('error', () => resolve(null));
    srv.listen(0, '127.0.0.1', () => {
      const port = srv.address().port;
      srv.close(() => resolve(port));
    });
  });
}

async function waitHealth(base, proc, timeoutMs = 25000) {
  const deadline = Date.now() + timeoutMs;
  let log = '';
  proc.stdout?.on('data', d => { log += d; });
  proc.stderr?.on('data', d => { log += d; });
  while (Date.now() < deadline) {
    if (proc.exitCode !== null) throw new Error('server exited early. log:\n' + log);
    try {
      const res = await fetch(base + '/api/health');
      if (res.ok) return;
    } catch { /* not up yet */ }
    await new Promise(r => setTimeout(r, 150));
  }
  proc.kill('SIGKILL');
  throw new Error('server health timeout. log:\n' + log);
}

export class HttpDriver {
  constructor(base, proc, dataDir, port, bin) {
    this.base = base;
    this.proc = proc;
    this.dataDir = dataDir;
    this.port = port;
    this.bin = bin;
    this.kind = 'http';
  }

  static async start() {
    const port = await probeFreePort();
    if (!port) return null;
    const bin = await mainBinary();
    const dataDir = fs.mkdtempSync(path.join(os.tmpdir(), 'flowcheck-data-'));
    const proc = spawn(bin, [], {
      cwd: repoRoot,
      env: { ...buildEnv(), PORT: String(port), DATA_DIR: dataDir },
      stdio: ['ignore', 'pipe', 'pipe'],
    });
    const base = `http://127.0.0.1:${port}`;
    await waitHealth(base, proc);
    return new HttpDriver(base, proc, dataDir, port, bin);
  }

  async request(method, p, body) {
    const res = await fetch(this.base + p, {
      method,
      headers: body !== undefined ? { 'Content-Type': 'application/json' } : undefined,
      body: body === undefined ? undefined : JSON.stringify(body),
    });
    const text = await res.text();
    let json = null;
    try { json = JSON.parse(text); } catch { /* html/text asset */ }
    return { status: res.status, json, text };
  }

  async api(method, p, body) {
    const r = await this.request(method, p, body);
    if (r.status >= 400) {
      const msg = (r.json && r.json.error && r.json.error.message) || `HTTP ${r.status} for ${method} ${p}`;
      throw new Error(msg);
    }
    return r.json;
  }

  async restart() {
    this.proc.kill('SIGTERM');
    await new Promise(resolve => {
      const t = setTimeout(resolve, 3000);
      this.proc.once('exit', () => { clearTimeout(t); resolve(); });
    });
    await new Promise(r => setTimeout(r, 250));
    const proc = spawn(this.bin, [], {
      cwd: repoRoot,
      env: { ...buildEnv(), PORT: String(this.port), DATA_DIR: this.dataDir },
      stdio: ['ignore', 'pipe', 'pipe'],
    });
    await waitHealth(this.base, proc);
    this.proc = proc;
  }

  async close() {
    try { this.proc.kill('SIGTERM'); } catch { /* already gone */ }
  }
}

export class HarnessDriver {
  constructor(proc) {
    this.proc = proc;
    this.kind = 'harness';
    this.seq = 0;
    this.pending = new Map();
    proc.stdout.setEncoding('utf8');
    proc.stdout.on('data', chunk => {
      for (const line of chunk.split('\n')) {
        const t = line.trim();
        if (!t) continue;
        let msg;
        try { msg = JSON.parse(t); } catch { continue; }
        const p = this.pending.get(msg.id);
        if (p) {
          this.pending.delete(msg.id);
          p.resolve(msg);
        }
      }
    });
    proc.on('exit', code => {
      for (const [, p] of this.pending) p.reject(new Error('harness exited code ' + code));
      this.pending.clear();
    });
  }

  static async start() {
    const bin = await harnessBinary();
    const dataDir = fs.mkdtempSync(path.join(os.tmpdir(), 'flowcheck-harness-'));
    const proc = spawn(bin, [], {
      cwd: repoRoot,
      env: { ...buildEnv(), HARNESS_DATA_DIR: dataDir, HARNESS_WEB_DIR: path.join(repoRoot, 'web') },
      stdio: ['pipe', 'pipe', 'pipe'],
    });
    proc.stderr.on('data', () => { /* harness logs go to stderr; keep pipe drained */ });
    return new HarnessDriver(proc);
  }

  send(msg) {
    return new Promise((resolve, reject) => {
      const id = ++this.seq;
      this.pending.set(id, { resolve, reject });
      this.proc.stdin.write(JSON.stringify({ id, ...msg }) + '\n', err => {
        if (err) { this.pending.delete(id); reject(err); }
      });
    });
  }

  async request(method, p, body) {
    const msg = await this.send({ method, path: p, body: body === undefined ? null : body });
    if (msg.error) throw new Error('harness transport error: ' + msg.error);
    return { status: msg.status || 500, json: msg.json ?? null, text: msg.text ?? '' };
  }

  async api(method, p, body) {
    const r = await this.request(method, p, body);
    if (r.status >= 400) {
      const msg = (r.json && r.json.error && r.json.error.message) || `HTTP ${r.status} for ${method} ${p}`;
      throw new Error(msg);
    }
    return r.json;
  }

  async restart() {
    const msg = await this.send({ op: 'restart' });
    if (msg.error) throw new Error('harness restart failed: ' + msg.error);
  }

  async close() {
    try { this.proc.stdin.end(); } catch {}
    try { this.proc.kill('SIGTERM'); } catch {}
  }
}

// createDriver prefers the real TCP server (full browser stack); falls back
// to the in-process real handler driver when binding is unavailable.
export async function createDriver() {
  try {
    const http = await HttpDriver.start();
    if (http) {
      console.log('[checks] driver: http-server');
      return http;
    }
  } catch (e) {
    console.log('[checks] http driver unavailable (' + e.message.split('\n')[0] + '); using in-process Go handler harness');
  }
  console.log('[checks] driver: go-handler-harness (no socket bind in this environment)');
  return HarnessDriver.start();
}
