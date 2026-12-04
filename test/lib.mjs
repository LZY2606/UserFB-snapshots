// Shared helpers for test/checks.mjs: builds the real Go binary once and
// drives `wizard engine` over the JSON-lines stdio protocol. Every file
// operation therefore runs in the actual Go implementation, in fresh
// directories under $TMPDIR. No network or browser is involved here; the
// browser UI is served by `wizard serve` and documented in README.md.
import { spawn, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import crypto from 'node:crypto';
import { fileURLToPath } from 'node:url';

export const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

export function sha256(buf) {
  return crypto.createHash('sha256').update(buf).digest('hex');
}

export function tmpRoot(prefix) {
  const base = process.env.TMPDIR || os.tmpdir();
  fs.mkdirSync(base, { recursive: true });
  return fs.mkdtempSync(path.join(base, prefix + '-'));
}

let buildPromise = null;
export function buildWizard() {
  if (buildPromise) return buildPromise;
  const p = new Promise((resolve, reject) => {
    const binDir = path.join(process.env.TMPDIR || os.tmpdir(), 'wizard-check-bin');
    fs.mkdirSync(binDir, { recursive: true });
    const bin = path.join(binDir, process.platform === 'win32' ? 'wizard.exe' : 'wizard');
    const extraPath = ['/opt/homebrew/bin', '/usr/local/go/bin', '/usr/lib/go/bin'];
    const env = {
      ...process.env,
      PATH: [...extraPath, process.env.PATH || ''].join(path.delimiter),
    };
    const goCmd = process.env.WIZARD_GO || 'go';
    const res = spawnSync(goCmd, ['build', '-o', bin, '.'], {
      cwd: repoRoot, env, encoding: 'utf8', timeout: 170000, maxBuffer: 16 * 1024 * 1024,
    });
    if (res.status !== 0) {
      reject(new Error('go build failed (status ' + res.status + ')\n' + (res.stdout || '') + '\n' + (res.stderr || '')));
      return;
    }
    resolve(bin);
  });
  buildPromise = p;
  p.catch(() => { buildPromise = null; });
  return p;
}

// EngineClient is a thin JSON-RPC-ish client for `wizard engine`.
export class EngineClient {
  constructor(bin) {
    this.child = spawn(bin, ['engine'], { stdio: ['pipe', 'pipe', 'pipe'], env: process.env });
    this.pending = new Map();
    this.events = [];
    this.waiters = [];
    this.nextId = 0;
    this.stderr = '';
    this.exitCode = null;
    this.exitSignal = null;
    this.exited = false;

    let buf = '';
    this.child.stdout.setEncoding('utf8');
    this.child.stdout.on('data', (chunk) => {
      buf += chunk;
      let nl;
      while ((nl = buf.indexOf('\n')) >= 0) {
        const line = buf.slice(0, nl).trim();
        buf = buf.slice(nl + 1);
        if (!line) continue;
        let msg;
        try { msg = JSON.parse(line); } catch { continue; }
        this._dispatch(msg);
      }
    });
    this.child.stderr.setEncoding('utf8');
    this.child.stderr.on('data', (d) => { this.stderr += d; });
    this.exitPromise = new Promise((resolve) => {
      this.child.on('exit', (code, signal) => {
        this.exitCode = code; this.exitSignal = signal; this.exited = true;
        for (const [id, p] of this.pending) { p.reject(new Error('engine exited before response: ' + id + ' ' + this.stderr.slice(-500))); }
        this.pending.clear();
        resolve({ code, signal });
      });
    });
  }

  _dispatch(msg) {
    if (msg.kind === 'response') {
      const p = this.pending.get(msg.id);
      if (!p) return;
      this.pending.delete(msg.id);
      if (msg.ok) p.resolve(msg.result);
      else p.reject(new Error(msg.error || 'engine error'));
    } else if (msg.kind === 'event') {
      const ev = msg.event;
      this.events.push(ev);
      for (const w of [...this.waiters]) {
        let hit = false;
        try { hit = w.pred(ev); } catch { hit = false; }
        if (hit) {
          this.waiters = this.waiters.filter((x) => x !== w);
          clearTimeout(w.timer);
          w.resolve(ev);
        }
      }
    }
  }

  request(cmd, args = {}, timeoutMs = 60000) {
    const id = String(++this.nextId);
    const payload = { id, cmd, ...args };
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        reject(new Error(`timeout waiting response for ${cmd} (id=${id})`));
      }, timeoutMs);
      this.pending.set(id, {
        resolve: (v) => { clearTimeout(timer); resolve(v); },
        reject: (e) => { clearTimeout(timer); reject(e); },
      });
      this.child.stdin.write(JSON.stringify(payload) + '\n');
    });
  }

  waitFor(pred, timeoutMs = 60000) {
    const found = this.events.find(pred);
    if (found) return Promise.resolve(found);
    return new Promise((resolve, reject) => {
      const entry = { pred, resolve: null, timer: null };
      entry.timer = setTimeout(() => {
        this.waiters = this.waiters.filter((w) => w !== entry);
        reject(new Error('waitFor timeout: ' + pred.toString().replace(/\s+/g, ' ').slice(0, 120)));
      }, timeoutMs);
      entry.resolve = (ev) => resolve(ev);
      this.waiters.push(entry);
      // Re-scan in case the event landed between the initial scan and registration.
      const again = this.events.find(pred);
      if (again) {
        this.waiters = this.waiters.filter((w) => w !== entry);
        clearTimeout(entry.timer);
        entry.resolve(again);
      }
    });
  }

  async init(root, planSteps) {
    await this.request('hello', {}, 15000);
    return this.request('init', { root, plan: planSteps ? { steps: planSteps } : undefined });
  }

  async journal() {
    const r = await this.request('status');
    return r.journal;
  }

  async cancel() {
    return this.request('cancel');
  }

  async release(gateId) {
    return this.request('release', { gateId });
  }

  kill(signal = 'SIGKILL') {
    try { this.child.kill(signal); } catch { /* already gone */ }
  }

  async close() {
    if (!this.exited) this.kill('SIGTERM');
    await Promise.race([this.exitPromise, new Promise((r) => setTimeout(r, 5000))]);
  }
}

// startEngine builds the binary and opens one engine process for a root.
export async function startEngine(root, planSteps) {
  const bin = await buildWizard();
  const eng = new EngineClient(bin);
  const init = await eng.init(root, planSteps);
  return { eng, init, bin };
}

export function readBytes(p) { return fs.readFileSync(p); }
export function writeText(p, text, mode) {
  fs.writeFileSync(p, text);
  if (mode != null) fs.chmodSync(p, mode);
}
