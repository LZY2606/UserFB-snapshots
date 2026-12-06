// test/e2e.mjs —— 全栈端到端：构建并启动真实 Go 中继（或连接 MENUSIM_URL），
// 用 Node 侧真实 actors（与浏览器页面同一套 actors.js/核心）作为文档/菜单/
// 控制三个客户端，通过 HTTP POST + SSE 跑全部五个剧本并断言。
//
// 运行：node test/e2e.mjs
// 可选：MENUSIM_URL=http://127.0.0.1:8787 连接已在运行的服务；
//       MENUSIM_ADDR=127.0.0.1:18787 自定义本次启动端口。
import { spawn, spawnSync } from 'node:child_process';
import os from 'node:os';
import path from 'node:path';
import fs from 'node:fs';
import { fileURLToPath } from 'node:url';
import { runScenario, SCENARIOS } from '../web/assets/scenarios.js';
import { createDocumentActor, createMenuActor } from '../web/assets/actors.js';

const here = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(here, '..');
const ADDR = process.env.MENUSIM_ADDR ?? '127.0.0.1:18787';
const BASE = process.env.MENUSIM_URL ?? `http://${ADDR}`;
const ownServer = !process.env.MENUSIM_URL;

function log(msg) { console.log(`[e2e] ${msg}`); }

async function waitForServer(base, timeoutMs = 90000) {
  const t0 = Date.now();
  while (Date.now() - t0 < timeoutMs) {
    try {
      const res = await fetch(`${base}/api/status`);
      if (res.ok) return true;
    } catch { /* not up yet */ }
    await new Promise((r) => setTimeout(r, 250));
  }
  throw new Error(`Go 服务在 ${timeoutMs}ms 内未就绪：${base}`);
}

function startGoServer() {
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'menusim-e2e-'));
  const bin = path.join(tmpDir, 'menusim');
  const env = {
    ...process.env,
    GOTELEMETRY: 'off',
    GOCACHE: process.env.GOCACHE ?? path.join(tmpDir, 'gocache'),
    GOTMPDIR: process.env.TMPDIR ?? os.tmpdir(),
  };
  log('构建 Go 中继…');
  const build = spawnSync('go', ['build', '-o', bin, '.'], { cwd: repoRoot, env, encoding: 'utf8', timeout: 120000 });
  if (build.status !== 0) {
    console.error(build.stdout, build.stderr);
    throw new Error('go build 失败（需要 Go 工具链）');
  }
  const child = spawn(bin, ['-addr', ADDR], { cwd: repoRoot, env, stdio: ['ignore', 'pipe', 'pipe'] });
  child.stdout.on('data', (d) => process.stdout.write(`[go] ${d}`));
  child.stderr.on('data', (d) => process.stderr.write(`[go] ${d}`));
  child.on('exit', (code) => log(`Go 进程退出 code=${code}`));
  return child;
}

// 极简 SSE 客户端（fetch + ReadableStream，不依赖任何第三方包）。
async function openSSE(base, role, handlers) {
  const res = await fetch(`${base}/events?role=${encodeURIComponent(role)}`);
  if (!res.ok || !res.body) throw new Error(`SSE ${role} 连接失败 ${res.status}`);
  const reader = res.body.getReader();
  const decoder = new TextDecoder();
  let buf = '';
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    buf += decoder.decode(value, { stream: true });
    let sep;
    while ((sep = buf.indexOf('\n\n')) >= 0) {
      const chunk = buf.slice(0, sep);
      buf = buf.slice(sep + 2);
      let event = 'message';
      const dataLines = [];
      for (const line of chunk.split('\n')) {
        if (line.startsWith('event:')) event = line.slice(6).trim();
        else if (line.startsWith('data:')) dataLines.push(line.slice(5).trim());
      }
      if (!dataLines.length) continue;
      let data;
      try { data = JSON.parse(dataLines.join('\n')); } catch { data = dataLines.join('\n'); }
      handlers[event]?.(data);
    }
  }
}

const postFrame = async (frame) => {
  const res = await fetch(`${BASE}/api/frame`, {
    method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify(frame),
  });
  if (!res.ok) throw new Error(`POST frame ${res.status}: ${await res.text()}`);
  return res.json();
};
const apiJSON = async (url, opts) => {
  const res = await fetch(`${BASE}${url}`, opts);
  if (!res.ok) throw new Error(`${url} -> ${res.status}`);
  return res.json();
};

let serverChild = null;
try {
  if (ownServer) {
    serverChild = startGoServer();
    await waitForServer(BASE);
  } else {
    await waitForServer(BASE, 10000);
  }
  log(`连接 ${BASE}`);

  const busFrames = [];
  const docActor = createDocumentActor({ post: postFrame });
  const menuActor = createMenuActor({ post: postFrame });

  // 三个 SSE 角色。
  openSSE(BASE, 'document', {
    frame: (f) => docActor.ingest(f),
    reset: () => docActor.model.reset(),
    hello: () => log('document SSE hello'),
  }).catch((e) => console.error('document SSE:', e.message));
  openSSE(BASE, 'menu', {
    frame: (f) => menuActor.ingest(f),
    reset: () => menuActor.sync.reset(),
    hello: () => {
      log('menu SSE hello → 请求当前快照');
      postFrame({ id: `sreq_e2e_${Date.now()}`, type: 'snapshot-request', from: 'menu', to: 'document', ts: Date.now(), docId: '', haveVersion: 0, reason: 'e2e-connected' });
    },
  }).catch((e) => console.error('menu SSE:', e.message));
  openSSE(BASE, 'control', {
    mirror: (d) => { if (d?.frame) busFrames.push(d.frame); },
    reset: () => { busFrames.length = 0; },
    hello: () => log('control SSE hello'),
  }).catch((e) => console.error('control SSE:', e.message));

  await new Promise((r) => setTimeout(r, 800));

  const env = {
    frames: busFrames,
    log: (text, level = 'info') => console.log(`  ${level === 'head' || level.startsWith('head-') ? '\n' : ''}[${level}] ${text}`),
    api: {
      reset: () => apiJSON('/api/session/reset', { method: 'POST' }),
      setAuto: (on) => apiJSON('/api/queue/auto', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ auto: on }) }),
      listQueue: () => apiJSON('/api/queue'),
      release: (qid) => apiJSON(`/api/queue/${encodeURIComponent(qid)}/release`, { method: 'POST' }),
      drop: (qid) => apiJSON(`/api/queue/${encodeURIComponent(qid)}/drop`, { method: 'POST' }),
      releaseAll: (order) => apiJSON('/api/queue/release-all', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ order }) }),
    },
    send: postFrame,
  };

  let failed = 0;
  for (const sc of SCENARIOS) {
    const result = await runScenario(sc.id, env);
    if (!result.ok) { failed += 1; console.error(`E2E_FAIL ${sc.id}: ${result.error}`); }
    else console.log(`E2E_PASS ${sc.id} assertions=${result.assertions} ms=${result.ms}`);
  }
  console.log(`\ne2e: ${SCENARIOS.length - failed}/${SCENARIOS.length} 剧本通过`);
  process.exitCode = failed === 0 ? 0 : 1;
} catch (err) {
  console.error('E2E 运行失败：', err);
  process.exitCode = 1;
} finally {
  if (serverChild) {
    serverChild.kill('SIGTERM');
    setTimeout(() => serverChild.kill('SIGKILL'), 2000).unref();
  }
}
