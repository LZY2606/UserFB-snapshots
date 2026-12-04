// lib.mjs — helpers for driving the real Go binary over stdio JSON-RPC.
import { spawn, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import os from 'node:os';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(here, '..');

// Build the real application binary once, into a sandbox-writable temp dir.
export function buildBinary() {
  const out = path.join(process.env.TMPDIR || os.tmpdir(), `componenttree-${process.pid}`);
  const env = {
    ...process.env,
    GOTELEMETRY: 'off',
    GOCACHE: path.join(repoRoot, '.gocache'),
    GOPATH: path.join(repoRoot, '.gopath'),
  };
  const r = spawnSync('go', ['build', '-o', out, './cmd/componenttree'], {
    cwd: repoRoot,
    env,
    encoding: 'utf8',
  });
  if (r.status !== 0) throw new Error('go build failed:\n' + r.stderr + r.stdout);
  return out;
}

// One long-lived backend process with line-delimited JSON-RPC.
export class Backend {
  constructor(bin) {
    this.proc = spawn(bin, [], { stdio: ['pipe', 'pipe', 'inherit'] });
    this.buf = '';
    this.queue = [];
    this.proc.stdout.setEncoding('utf8');
    this.proc.stdout.on('data', (chunk) => {
      this.buf += chunk;
      let nl;
      while ((nl = this.buf.indexOf('\n')) >= 0) {
        const line = this.buf.slice(0, nl).trim();
        this.buf = this.buf.slice(nl + 1);
        if (!line) continue;
        const wait = this.queue.shift();
        if (wait) wait(JSON.parse(line));
      }
    });
  }

  call(method, params = {}) {
    return new Promise((resolve, reject) => {
      this.queue.push((msg) => (msg.error ? reject(new Error(msg.error)) : resolve(msg.result)));
      this.proc.stdin.write(JSON.stringify({ method, params }) + '\n');
    });
  }

  async state() {
    return this.call('state');
  }

  stop() {
    this.proc.stdin.end();
  }
}

// Convenience specs reused by the checks, mirroring materials/cases.json.
export const pChildren = [
  { id: 'a', name: 'PaymentApi', kind: 'component', hasChildren: false },
  { id: 'b', name: 'LedgerWriter', kind: 'component', hasChildren: false },
];

export function assetPath(rel) {
  return path.join(repoRoot, 'web', 'assets', rel);
}

export function readAsset(rel) {
  return fs.readFileSync(assetPath(rel), 'utf8');
}
