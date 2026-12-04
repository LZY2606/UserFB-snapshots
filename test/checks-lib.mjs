// Shared helpers for test/checks.mjs. The helpers drive the real Go engine
// through the NDJSON harness (test/harness), which uses the same internal/notebook
// package as the HTTP server. This avoids depending on TCP binding, which many
// sandboxes prohibit.
import {spawnSync} from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';

const root = path.resolve(import.meta.dirname, '..');

export function goBinary() {
  // Prefer an explicit path; otherwise build a temp harness from source.
  if (process.env.NOTEBOOK_HARNESS) return process.env.NOTEBOOK_HARNESS;
  const bin = path.join(process.env.TMPDIR || '/tmp', 'notebook-harness-' + process.pid);
  const r = spawnSync('go', ['build', '-o', bin, './test/harness'], {cwd: root, encoding: 'utf8'});
  if (r.status !== 0) {
    throw new Error('go build failed: ' + (r.stderr || r.error?.message));
  }
  return bin;
}

export class Driver {
  constructor(bin) { this.bin = bin; this.lines = []; }

  add(id, expr, opts = {}) {
    this.lines.push(JSON.stringify({op: 'add', id, expr, name: opts.name ?? '', delay: opts.delay ?? '0'}));
    return this;
  }
  setName(id, name) { this.lines.push(JSON.stringify({op: 'setName', id, name})); return this; }
  setExpr(id, expr) { this.lines.push(JSON.stringify({op: 'setExpr', id, expr})); return this; }
  setDelay(id, delay) { this.lines.push(JSON.stringify({op: 'setDelay', id, delay})); return this; }
  move(id, index) { this.lines.push(JSON.stringify({op: 'move', id, index})); return this; }
  remove(id) { this.lines.push(JSON.stringify({op: 'remove', id})); return this; }
  run(target) { this.lines.push(JSON.stringify({op: 'run', target})); return this; }
  cancel(target) { this.lines.push(JSON.stringify({op: 'cancel', target})); return this; }
  release(bucket) { this.lines.push(JSON.stringify({op: 'release', bucket})); return this; }
  save(p) { this.lines.push(JSON.stringify({op: 'save', path: p})); return this; }
  load(p) { this.lines.push(JSON.stringify({op: 'load', path: p})); return this; }
  state() { this.lines.push(JSON.stringify({op: 'state'})); return this; }

  execute() {
    const input = this.lines.join('\n') + '\n';
    const r = spawnSync(this.bin, [], {input, encoding: 'utf8', timeout: 120000});
    if (r.status !== 0) throw new Error('harness failed: ' + (r.stderr || r.error?.message));
    return (r.stdout || '').split('\n').filter(Boolean).map(x => JSON.parse(x));
  }
}

export function cell(state, id) {
  return (state.cells || []).find(c => c.id === id) || null;
}
export function taskFor(state, id) {
  return (state.tasks || []).find(t => t.cellId === id) || null;
}
export function tasksFor(state, id) {
  return (state.tasks || []).filter(t => t.cellId === id);
}
export function runFor(state, target) {
  return (state.runs || []).find(r => r.target === target) || null;
}
export function bucket(state, b) {
  return (state.buckets || []).find(x => x.bucket === b) || null;
}

/* --- minimal real-browser driver (see test/browser-demo.mjs) --- */

export function findBrowser() {
  const names = ['chromium', 'chromium-browser', 'google-chrome', 'google-chrome-stable', 'chrome'];
  const dirs = (process.env.PATH || '').split(':');
  for (const d of dirs) {
    for (const n of names) {
      const p = path.join(d, n);
      if (fs.existsSync(p)) return p;
    }
  }
  const mac = ['/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
    '/Applications/Chromium.app/Contents/MacOS/Chromium'];
  for (const p of mac) if (fs.existsSync(p)) return p;
  return null;
}

