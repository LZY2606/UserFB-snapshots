// test/checks.mjs — required application checks for task_support/run-checks.mjs.
//
// Each group calls the REAL Go implementation: it builds ./cmd/borrowcheck
// with the standard toolchain and drives the same binary either over its HTTP
// service (/api/check, /api/trace, /api/replay) or, when the sandbox forbids
// local TCP binding, through the binary's check/trace/replay CLI modes (same
// analyzer and independent replayer packages). The browser DSL parser shipped
// in web/editor.mjs is exercised as well. No Python, no mocked analyzer.

import { spawnSync, spawn } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { parseDSL } from '../web/editor.mjs';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const WEB_DIR = path.join(ROOT, 'web');

const materialsDoc = JSON.parse(fs.readFileSync(path.join(ROOT, 'materials', 'cases.json'), 'utf8'));
const materialInput = Object.fromEntries(materialsDoc.cases.map((c) => [c.name, c.input]));
const borrowSample = JSON.parse(fs.readFileSync(path.join(ROOT, 'materials', 'borrow-program.json'), 'utf8'));
const examples = JSON.parse(fs.readFileSync(path.join(WEB_DIR, 'examples.json'), 'utf8'));
const exampleById = Object.fromEntries(examples.map((e) => [e.id, e]));

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function findGo() {
  const candidates = [process.env.GO_BIN, 'go', '/opt/homebrew/bin/go', '/usr/local/go/bin/go', '/usr/local/bin/go']
    .filter(Boolean);
  for (const g of candidates) {
    const r = spawnSync(g, ['version'], { encoding: 'utf8' });
    if (!r.error && r.status === 0 && /go version/.test(r.stdout || '')) return g;
  }
  try {
    const which = spawnSync('sh', ['-lc', 'command -v go'], { encoding: 'utf8' });
    const p = (which.stdout || '').trim();
    if (p && spawnSync(p, ['version'], { encoding: 'utf8' }).status === 0) return p;
  } catch { /* fall through */ }
  return null;
}

let buildPromise = null;
function ensureBinary() {
  if (!buildPromise) {
    buildPromise = (async () => {
      const go = findGo();
      if (!go) throw new Error('未找到 Go 工具链：请安装 Go 1.22+ 并确保 go 在 PATH 中');
      const dir = path.join(process.env.TMPDIR || os.tmpdir(), 'borrowcheck-checks');
      fs.mkdirSync(dir, { recursive: true });
      const bin = path.join(dir, `borrowcheck-${process.pid}-${Date.now()}`);
      const env = {
        ...process.env,
        GOTELEMETRY: 'off',
        GOTOOLCHAIN: process.env.GOTOOLCHAIN || 'local',
      };
      if (!env.GOCACHE) env.GOCACHE = path.join(dir, 'gocache');
      const built = spawnSync(go, ['build', '-o', bin, './cmd/borrowcheck'], {
        cwd: ROOT, env, encoding: 'utf8', timeout: 170000,
      });
      if (built.status !== 0) {
        throw new Error(`go build 失败:\n${built.stdout || ''}\n${built.stderr || ''}`);
      }
      return { bin, env };
    })();
  }
  return buildPromise;
}

async function httpJSON(url, payload) {
  const ctrl = new AbortController();
  const timer = setTimeout(() => ctrl.abort(), 20000);
  try {
    const r = await fetch(url, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify(payload),
      signal: ctrl.signal,
    });
    const body = await r.json();
    if (!r.ok) throw new Error(body?.error?.message || `HTTP ${r.status}`);
    return body;
  } finally {
    clearTimeout(timer);
  }
}

function cliJSON(bin, env, args, payload) {
  const r = spawnSync(bin, args, {
    input: JSON.stringify(payload),
    encoding: 'utf8',
    timeout: 60000,
    maxBuffer: 16 * 1024 * 1024,
    env,
  });
  if (r.error) throw r.error;
  if (r.status !== 0) {
    throw new Error(`borrowcheck ${args.join(' ')} 退出码 ${r.status}: ${(r.stderr || '').slice(0, 800)}`);
  }
  try {
    return JSON.parse(r.stdout);
  } catch {
    throw new Error(`CLI 输出不是 JSON: ${(r.stdout || '').slice(0, 400)}`);
  }
}

// Creates a fresh API handle per check group: prefers the real HTTP service
// (random loopback port); if listen is blocked (e.g. Seatbelt EPERM), falls
// back to the same binary's stdin/stdout CLI modes.
async function createApi(built) {
  const child = spawn(built.bin, ['serve', '-addr', '127.0.0.1:0', '-web', WEB_DIR], {
    cwd: ROOT, env: built.env, stdio: ['ignore', 'pipe', 'pipe'],
  });
  let readyAddr = null;
  child.stdout.on('data', (d) => {
    const m = String(d).match(/BORROWCHECK_READY addr=(\S+)/);
    if (m) readyAddr = m[1];
  });
  child.stderr.on('data', () => { /* server logs go to stderr */ });

  const deadline = Date.now() + 6000;
  while (Date.now() < deadline) {
    if (child.exitCode !== null) break; // bind failure -> fast CLI fallback
    if (readyAddr) {
      try {
        const health = await fetch(`http://${readyAddr}/healthz`);
        if (health.ok) break;
      } catch { /* still starting */ }
    }
    await sleep(80);
  }

  if (readyAddr && child.exitCode === null) {
    const base = `http://${readyAddr}`;
    return {
      mode: 'http',
      base,
      async check(input) { return httpJSON(`${base}/api/check`, input); },
      async trace(program, assignment) {
        return httpJSON(`${base}/api/trace`, { program, assignment });
      },
      async replay(program, loc, witness) {
        return httpJSON(`${base}/api/replay`, { program, loc, witness });
      },
      async get(path) {
        const r = await fetch(`${base}${path}`);
        return { status: r.status, text: await r.text() };
      },
      close() {
        try { child.kill('SIGTERM'); } catch { /* already gone */ }
        try { child.stdout?.destroy(); } catch { /* noop */ }
        try { child.stderr?.destroy(); } catch { /* noop */ }
      },
    };
  }

  try { child.kill('SIGKILL'); } catch { /* noop */ }
  return {
    mode: 'cli',
    async check(input) { return cliJSON(built.bin, built.env, ['check'], input); },
    async trace(program, assignment) { return cliJSON(built.bin, built.env, ['trace'], { program, assignment }); },
    async replay(program, loc, witness) {
      return cliJSON(built.bin, built.env, ['replay'], { program, loc, witness });
    },
    async get() { return { status: 0, text: '' }; },
    close() {},
  };
}

async function withApi(fn) {
  const built = await ensureBinary();
  const api = await createApi(built);
  try {
    return await fn(api);
  } finally {
    api.close();
  }
}

// ---------------------------------------------------------------------------
// Group 1: normal sharing
// ---------------------------------------------------------------------------
const normal = {
  name: 'normal',
  async run(c) {
    // The shipped browser example DSL must parse to the exact material AST.
    const ex = exampleById.normal;
    const parsed = parseDSL(ex.dsl);
    c.ok(parsed.ok, 'normal 示例 DSL 应解析成功' + (parsed.ok ? '' : `: ${JSON.stringify(parsed.errors)}`));
    c.equal(JSON.stringify(parsed.program), JSON.stringify(materialInput.normal.program),
      '浏览器 DSL 解析结果与 materials/cases.json normal 输入一致');

    await withApi(async (api) => {
      c.ok(api.mode === 'http' || api.mode === 'cli', `真实 Go 实现可用（模式 ${api.mode}）`);
      const rep = await api.check(materialInput.normal);
      c.equal(rep.schema, 1, '报告 schema=1');
      c.equal(rep.diagnostics.length, 0, '正常共享程序没有任何诊断');
      c.equal(rep.assignmentCount, 1, '无 flag 时只枚举 1 个取值');
      c.equal(rep.instructionCount, 7, 'normal 共 7 条简单指令位置');
      c.ok(/^[0-9a-f]{64}$/.test(rep.programHash), '报告带 64 位 programHash');

      const tr = await api.trace(materialInput.normal, {});
      c.equal(tr.trace.steps.length, 7, '轨迹包含 7 个顺序步骤');
      c.ok(tr.trace.steps.every((s) => s.ok), 'normal 轨迹每一步都合法');
      const endR = tr.trace.steps.find((s) => s.text === 'end r');
      c.ok(Boolean(endR && endR.ok && /结束引用 r/.test(endR.event)), 'end r 成功并产生叙述');
      const byName = Object.fromEntries(tr.trace.final.bindings.map((b) => [b.name, b]));
      c.equal(byName.r.active, false, '结束后 r 不再活跃');
      c.equal(byName.s.active, true, 'r 结束后共享引用 s 仍活跃');
      c.equal(byName.A.resource, byName.r.resource, 'A 与 r 共享同一资源');
      c.equal(byName.A.resource, byName.s.resource, 'A 与 s 共享同一资源');

      if (api.mode === 'http') {
        const index = await api.get('/');
        c.equal(index.status, 200, 'HTTP 服务返回编辑器首页');
        c.ok(index.text.includes('借用图路径敏感检查器'), '首页是原生浏览器指令编辑页');
        const editorJs = await api.get('/app.js');
        c.equal(editorJs.status, 200, 'app.js 静态资源可访问');
        const examples = await api.get('/examples.json');
        c.equal(examples.status, 200, 'examples.json 可访问');
      }
    });
  },
};

// ---------------------------------------------------------------------------
// Group 2: counterexample — reborrow freeze / recovery + minimal witness
// ---------------------------------------------------------------------------
const counterexample = {
  name: 'counterexample',
  async run(c) {
    const ex = exampleById.freeze;
    const parsed = parseDSL(ex.dsl);
    c.ok(parsed.ok, 'freeze 示例 DSL 应解析成功');
    c.equal(JSON.stringify(parsed.program), JSON.stringify(materialInput.counterexample.program),
      'freeze DSL 与 materials counterexample 输入一致');

    await withApi(async (api) => {
      const input = materialInput.counterexample;
      const rep = await api.check(input);
      c.equal(rep.diagnostics.length, 1, 'counterexample 恰有 1 个违规位置');
      const d = rep.diagnostics[0];
      c.equal(d.loc, 3, '违规位于第 4 条 write p（DFS loc=3）');
      c.equal(d.code, 'EXCLUSIVE_FROZEN_BY_CHILD', '违规码为独占引用被孩子冻结');
      c.ok(/冻结/.test(d.message) && /c/.test(d.message), '消息说明 p 被子引用 c 冻结');
      c.equal(d.witness.rank, 0, '无 flag 时最小见证 rank=0');
      c.equal(JSON.stringify(d.witness.assignment), '{}', '见证赋值为空');

      const chainNames = d.chain.map((n) => n.name);
      c.equal(JSON.stringify(chainNames), JSON.stringify(['A', 'p', 'c']), '借用链为 A(所有者) → p(独占) → c(子引用)');
      const pNode = d.chain.find((n) => n.name === 'p');
      const cNode = d.chain.find((n) => n.name === 'c');
      c.ok(Boolean(pNode.frozen), '链中 p 标记为冻结');
      c.ok(Boolean(cNode.blocking), '链中 c 标记为阻断子引用');

      // Independent replayer must reproduce the witness without the analyzer.
      const verdict = await api.replay(input, d.loc, d.witness);
      c.equal(verdict.stale, false, '匹配哈希的见证不是 stale');
      c.equal(verdict.reproduces, true, '独立重放复现 loc3 违规');
      c.equal(verdict.code, 'EXCLUSIVE_FROZEN_BY_CHILD', '独立重放给出同一违规码');
      c.equal(JSON.stringify(verdict.chain.map((n) => n.name)), JSON.stringify(['A', 'p', 'c']),
        '独立重放器重建同一借用链');

      // Step trace: rejection at step 4, recovery event at end c, legal write at 6.
      const tr = await api.trace(input, d.witness.assignment);
      c.equal(tr.trace.steps.length, 6, 'counterexample 共 6 步');
      c.equal(tr.trace.steps[3].ok, false, '第 4 步 write p 被拒绝');
      c.ok(tr.trace.steps[3].state.frozen.includes('p'), '违规时刻 p 在冻结集合中');
      c.equal(tr.trace.steps[4].ok, true, '第 5 步 end c 成功');
      c.ok(/恢复/.test(tr.trace.steps[4].event), 'end c 的叙述包含冻结解除/恢复');
      c.equal(tr.trace.steps[5].ok, true, '第 6 步 write p 在恢复后合法');
      c.equal(tr.trace.steps[5].state.frozen.length, 0, '恢复后冻结集合为空');

      // Material borrow-program: flag correlation and false<true minimality.
      const bp = await api.check(borrowSample);
      c.equal(bp.diagnostics.length, 1, 'borrow-program 只有 1 个违规位置');
      const bd = bp.diagnostics[0];
      c.equal(bd.loc, 5, 'borrow-program 违规在第一个 write r（loc=5）');
      c.equal(bd.witness.assignment.b, false, 'false<true 下最小见证取 b=false');
      c.equal(bd.witness.rank, 0, '最小见证枚举 rank=0');
      c.equal((bd.frame ?? []).length, 0, '第一个 write r 位于 if 块之后的顶层，帧为空（关联体现在链根 B）');
      c.equal(bd.chain[0].name, 'B', 'b=false 走 else 分支，借用链根是 B 而非 A');

      const vMin = await api.replay(borrowSample, 5, bd.witness);
      c.equal(vMin.reproduces, true, '最小见证 b=false 经独立重放复现');
      const vTrue = await api.replay(borrowSample, 5, {
        programHash: bd.witness.programHash, assignment: { b: true },
      });
      c.equal(vTrue.reproduces, true, 'b=true 同样违规（检查了所有开关取值）');
      const vAfterEnd = await api.replay(borrowSample, 7, {
        programHash: bd.witness.programHash, assignment: { b: false },
      });
      c.equal(vAfterEnd.reproduces, false, 'end s 之后 loc7 的 write r 合法');

      // Editing invalidates old witnesses server-side: a changed program with
      // the old programHash must be refused as stale and never replayed.
      const edited = JSON.parse(JSON.stringify(borrowSample));
      edited.program[4] = 'write s'; // was "write r"
      const repEdited = await api.check(edited);
      c.ok(repEdited.programHash !== bd.witness.programHash, '编辑后 programHash 改变');
      c.equal(repEdited.diagnostics[0]?.code, 'SHARED_REFERENCE_READONLY', '新指令 write s 产生新的共享只读诊断');
      const stale = await api.replay(edited, 5, bd.witness);
      c.equal(stale.stale, true, '旧见证作用于新指令时被服务端判定 stale 并拒绝');
      c.equal(stale.reproduces, false, 'stale 见证不会被重放为新程序的违规');
    });
  },
};

// ---------------------------------------------------------------------------
// Group 3: recovery — correlated branches must not produce fake conflicts
// ---------------------------------------------------------------------------
const recovery = {
  name: 'recovery',
  async run(c) {
    const ex = exampleById.branches;
    const parsed = parseDSL(ex.dsl);
    c.ok(parsed.ok, 'branches 示例 DSL 应解析成功');
    c.equal(JSON.stringify(parsed.program), JSON.stringify(materialInput.recovery.program),
      'branches DSL 与 materials recovery 输入一致');

    await withApi(async (api) => {
      const input = materialInput.recovery;
      const rep = await api.check(input);
      c.equal(rep.diagnostics.length, 0, '相关分支程序在所有取值下合法（不得拼出假冲突）');
      c.equal(rep.assignmentCount, 2, '开关 b 的 true/false 两个取值都被检查');
      c.equal(JSON.stringify(rep.runs.map((r) => r.illegalLocs)), JSON.stringify([[], []]),
        '两条枚举路径的违规位置列表均为空');

      const tTrue = await api.trace(input, { b: true });
      const tFalse = await api.trace(input, { b: false });
      const snapTrue = Object.fromEntries(tTrue.trace.final.bindings.map((b) => [b.name, b]));
      const snapFalse = Object.fromEntries(tFalse.trace.final.bindings.map((b) => [b.name, b]));
      c.equal(snapTrue.r.resource, snapTrue.A.resource, 'b=true 关联：r 借用 A 的资源');
      c.ok(snapTrue.r.resource !== snapTrue.B.resource, 'b=true 时 r 不借用 B');
      c.equal(snapFalse.r.resource, snapFalse.B.resource, 'b=false 关联：r 借用 B 的资源');
      c.ok(snapFalse.r.resource !== snapFalse.A.resource, 'b=false 时 r 不借用 A');

      const writeB = tTrue.trace.steps.find((s) => s.loc === 4);
      const writeA = tFalse.trace.steps.find((s) => s.loc === 5);
      c.ok(Boolean(writeB && writeB.ok), 'b=true 路径上 write B 合法（r 关联到 A）');
      c.ok(Boolean(writeA && writeA.ok), 'b=false 路径上 write A 合法（r 关联到 B）');
      c.equal(writeB.frame[0].branch, 'then', 'write B 位于 b=true 的 then 分支');
      c.equal(writeA.frame[0].branch, 'else', 'write A 位于 b=false 的 else 分支');

      // Independent replayer confirms the non-violation witness.
      const v = await api.replay(input, 4, { programHash: rep.programHash, assignment: { b: true } });
      c.equal(v.stale, false, '哈希匹配');
      c.equal(v.reproduces, false, '独立重放确认 b=true 下 loc4 不违规');
      const v2 = await api.replay(input, 5, { programHash: rep.programHash, assignment: { b: false } });
      c.equal(v2.reproduces, false, '独立重放确认 b=false 下 loc5 不违规');
    });
  },
};

export const checks = [normal, counterexample, recovery];
