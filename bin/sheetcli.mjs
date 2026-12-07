#!/usr/bin/env node
// bin/sheetcli.mjs — builds (on demand) and runs the Go sheetcli engine.
//
// The Go toolchain is the source of truth; this wrapper only points the
// build at a repo-local cache and forwards stdin/stdout. The binary is
// reused when it is newer than every Go source file.

import fs from 'node:fs';
import path from 'node:path';
import {spawnSync} from 'node:child_process';
import {fileURLToPath} from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const repo = path.resolve(here, '..');
const buildDir = path.join(repo, '.build');
const binary = path.join(buildDir, 'sheetcli');

function newestSourceMtime() {
  let newestMs = 0;
  const stack = [path.join(repo, 'internal'), path.join(repo, 'cmd', 'sheetcli'), path.join(repo, 'go.mod')];
  while (stack.length) {
    const item = stack.pop();
    const st = fs.statSync(item);
    if (st.isDirectory()) {
      for (const entry of fs.readdirSync(item, {withFileTypes: true})) {
        stack.push(path.join(item, entry.name));
      }
    } else if (item.endsWith('.go') || item.endsWith('.json') || item.endsWith('go.mod')) {
      newestMs = Math.max(newestMs, st.mtimeMs);
    }
  }
  return newestMs;
}

function buildIfNeeded() {
  fs.mkdirSync(buildDir, {recursive: true});
  if (fs.existsSync(binary) && fs.statSync(binary).mtimeMs > newestSourceMtime()) return;
  const env = {
    ...process.env,
    GOTELEMETRY: 'off',
    GOCACHE: path.join(buildDir, 'gocache'),
    GOPATH: path.join(buildDir, 'gopath'),
    GOTMPDIR: process.env.TMPDIR || path.join(buildDir, 'tmp'),
    GOFLAGS: '-mod=mod',
  };
  fs.mkdirSync(env.GOTMPDIR, {recursive: true});
  const res = spawnSync('go', ['build', '-o', binary, './cmd/sheetcli'], {
    cwd: repo,
    env,
    encoding: 'utf8',
    timeout: 180000,
  });
  if (res.error) throw new Error(`go build failed to start: ${res.error.message}`);
  if (res.status !== 0) {
    throw new Error(`go build failed:\n${(res.stderr || '').trim()}\n${(res.stdout || '').trim()}`);
  }
}

buildIfNeeded();
// stdio: inherit forwards the caller's stdin pipe to the Go process and its
// stdout/stderr straight back, so piping a JSON program works end to end.
const res = spawnSync(binary, [], {stdio: 'inherit', timeout: 180000});
if (res.error) throw res.error;
process.exit(res.status === 0 ? 0 : 2);
