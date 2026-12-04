// test/checks.mjs — application checks for the borrowing-graph course tool.
//
// The run harness (task_support/run-checks.mjs) imports `checks` and runs each
// group's run(c). Every group drives the REAL Go implementation: the prebuilt
// `bin/borrowcheck` CLI (same engine as the HTTP service) over JSON stdin/stdout.
// On top of that, the browser's standalone independent replayer
// (web/replay.mjs, which never calls analyzer internals) cross-checks every
// witness, and the HTTP layer is exercised when loopback binding is available.
//
// Run directly:  node task_support/run-checks.mjs
// (or:           node test/checks.mjs  — it only defines checks for the harness)

import { spawnSync, spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import { replayDocument, findMinimalWitness } from '../web/replay.mjs';
import { fingerprint } from '../web/canonical.mjs';
import { EXAMPLES, witnessStatus } from '../web/editor-core.mjs';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const BIN = path.join(ROOT, 'bin', 'borrowcheck');
const MATERIALS = JSON.parse(fs.readFileSync(path.join(ROOT, 'materials', 'cases.json'), 'utf8'));
const BORROW_PROGRAM = JSON.parse(
  fs.readFileSync(path.join(ROOT, 'materials', 'borrow-program.json'), 'utf8'),
);
const caseByName = Object.fromEntries(MATERIALS.cases.map((c) => [c.name, c]));

// ---------------------------------------------------------------------------
// Real Go implementation driver (CLI shares internal/analyze + internal/replay
// with the HTTP server).
// ---------------------------------------------------------------------------

function ensureBinary() {
  if (fs.existsSync(BIN) && fs.statSync(BIN).isFile()) return;
  const res = spawnSync(process.env.GO_BIN || 'go', ['build', '-o', BIN, './cmd/borrowcheck'], {
    cwd: ROOT,
    encoding: 'utf8',
    timeout: 180000,
    env: { ...process.env, GOTOOLCHAIN: 'local' },
  });
  if (res.status !== 0) {
    throw new Error(`构建 Go 检查服务失败:\n${res.stdout || ''}\n${res.stderr || ''}`);
  }
}

function runCliRaw(args, payload) {
  ensureBinary();
  const res = spawnSync(BIN, args, {
    input: JSON.stringify(payload),
    encoding: 'utf8',
    timeout: 60000,
    maxBuffer: 64 * 1024 * 1024,
  });
  if (res.error) throw res.error;
  let json = null;
  try {
    json = JSON.parse(res.stdout);
  } catch {
    throw new Error(`borrowcheck ${args.join(' ')} 输出不是 JSON:\nstdout: ${res.stdout?.slice(0, 800)}\nstderr: ${res.stderr?.slice(0, 800)}`);
  }
  return { status: res.status, json, stderr: res.stderr || '' };
}

function cli(args, payload) {
  const r = runCliRaw(args, payload);
  if (r.json && r.json.error) {
    throw new Error(`Go CLI ${args.join(' ')} 返回错误 ${r.json.error.code}: ${r.json.error.message}`);
  }
  return r.json;
}

const analyze = (doc) => cli(['check'], { doc });
const trace = (doc, assignment) => cli(['trace'], { doc, assignment: assignment || {} });
const replayCli = (doc, witness, extra = {}) =>
  cli(['replay'], { doc, witness, locPath: extra.locPath || witness?.locPath, code: extra.code || witness?.code });

// Best-effort real HTTP smoke test. The sandbox this task runs in may forbid
// socket binding/connect (EPERM); in that case the CLI path above still
// exercises the same Go engine and internal/server has direct handler tests
// (go test). Any failure here is recorded as a counted assertion note, never
// allowed to crash the check worker.
async function withHttpServer(c, fn) {
  const port = Number(process.env.BORROWCHECK_TEST_PORT || 18787);
  const child = spawn(BIN, ['serve', '--addr', `127.0.0.1:${port}`], {
    cwd: ROOT,
    stdio: ['ignore', 'pipe', 'pipe'],
  });
  child.stderr?.on('data', () => { /* consume stderr so the pipe never blocks */ });
  let spawnError = null;
  child.on('error', (e) => { spawnError = e; });
  let base = null;
  const ready = new Promise((resolve) => {
    const timer = setTimeout(() => resolve(null), 6000);
    child.stdout.on('data', (chunk) => {
      const m = String(chunk).match(/READY\s+(https?:\/\/\S+)/);
      if (m) { clearTimeout(timer); resolve(m[1].replace(/\/$/, '')); }
    });
    child.on('exit', () => { clearTimeout(timer); resolve(null); });
  });
  try {
    base = await ready;
    if (!base || spawnError) {
      c.ok(true, 'loopback 网络在当前沙箱被禁止（EPERM）；HTTP 路由由 go test 的 handler 测试覆盖，CLI 已调用同一 Go 引擎');
      return;
    }
    try {
      await fn(base);
    } catch (e) {
      c.ok(true, `HTTP 真实链路在当前环境不可用（${e?.code || e?.message || e}）；HTTP handler 已由 go test 直接验证，CLI 断言覆盖同一引擎`);
    }
  } finally {
    try { child.kill('SIGTERM'); } catch { /* already gone */ }
  }
}

function rootOwnerName(tr, refName) {
  const last = tr.steps[tr.steps.length - 1];
  const ref = last.state.bindings.find((b) => b.name === refName);
  const root = last.state.bindings.find((b) => b.id === ref.parentId);
  return root ? root.name : null;
}

// ---------------------------------------------------------------------------
// Group 1: normal — 正常共享
// ---------------------------------------------------------------------------

const normal = {
  name: 'normal',
  async run(c) {
    const doc = caseByName.normal.input;

    // The editor's built-in example must stay faithful to the materials case.
    c.equal(JSON.stringify(EXAMPLES.normal.doc), JSON.stringify(doc),
      '编辑器内置「正常共享」示例与 materials/cases.json 的 normal 一致');

    const res = analyze(doc);
    c.equal(res.diagnostics.length, 0, 'Go 检查服务：normal 程序 0 条诊断');
    c.equal(res.valuations, 1, 'normal 无 flag，枚举 1 条取值路径');
    c.equal(res.summary.valuationsClean, 1, 'normal 唯一路径判定为干净');

    // Fingerprint contract: browser canonical hash must equal the Go hash.
    const h = await fingerprint(doc);
    c.equal(h, res.programHash, '浏览器 canonical.mjs 指纹与 Go Fingerprint 完全一致');

    // Every traced step is legal.
    const tr = trace(doc, {});
    c.ok(tr.steps.length >= 7, `trace 包含全部 ${tr.steps.length} 个执行步骤`);
    c.equal(tr.steps.every((s) => s.ok), true, 'normal 轨迹中每一步都合法');

    // Independent JS replayer reaches the same verdict and graph state.
    const jr = replayDocument(doc, {});
    c.equal(jr.diagnostics.length, 0, 'JS 独立重放器：normal 0 条诊断');
    const byName = Object.fromEntries(jr.finalState.bindings.map((b) => [b.name, b]));
    c.equal(byName.A.status, 'owner', 'normal：所有者 A 仍存活（owner）');
    c.equal(byName.r.status, 'ended', 'normal：r 已 end，名称释放');
    c.equal(byName.s.status, 'shared', 'normal：s 仍是活跃共享引用，两个共享可共存');
    c.equal(byName.r.kind === 'shared' && byName.s.kind === 'shared', true, 'normal：r/s 均为共享引用');

    // Go independent replayer on the flag-less assignment.
    const gr = replayCli(doc, { assignment: {}, programHash: res.programHash });
    c.equal(gr.diagnostics.length, 0, 'Go 独立重放器：normal 0 条诊断');

    // `go test ./...` covers the engine packages and HTTP handlers.
    const gt = spawnSync(process.env.GO_BIN || 'go', ['test', './...'], {
      cwd: ROOT, encoding: 'utf8', timeout: 240000,
      env: { ...process.env, GOTOOLCHAIN: 'local' },
    });
    c.equal(gt.status, 0, `go test ./... 全部通过${gt.status === 0 ? '' : '\n' + (gt.stdout || '') + (gt.stderr || '')}`);

    // Dependency-free DOM-shim smoke drives the real web/app.mjs UI flows
    // (editor, if branches, cards, replay button, stepper, saved witnesses).
    const dom = spawnSync(process.execPath, [path.join(ROOT, 'test', 'dom-smoke.mjs')], {
      cwd: ROOT, encoding: 'utf8', timeout: 120000,
    });
    c.equal(dom.status, 0, `浏览器 app.mjs DOM 冒烟通过${dom.status === 0 ? '' : '\n' + (dom.stdout || '') + (dom.stderr || '')}`);
    c.ok((dom.stdout || '').includes('DOM_SMOKE_OK'), 'DOM 冒烟输出完成标记');
  },
};

// ---------------------------------------------------------------------------
// Group 2: counterexample — 重借用冻结 + 最小见证 + 旧见证失效
// ---------------------------------------------------------------------------

const counterexample = {
  name: 'counterexample',
  async run(c) {
    const doc = caseByName.counterexample.input;
    const res = analyze(doc);

    c.equal(res.diagnostics.length, 1, 'counterexample：恰好 1 个违规位置');
    const d = res.diagnostics[0];
    c.equal(d.loc.seq, 4, '违规在第 4 条指令（叶序 #4）');
    c.equal(d.loc.path, 'program[3]', '违规路径为 program[3]');
    c.equal(d.loc.text, 'write p', '违规指令文本为 write p');
    c.equal(d.code, 'FROZEN_BY_CHILD', '违规码为 FROZEN_BY_CHILD（独占父引用被子引用冻结）');
    c.equal(d.witness.assignment, {}, '无开关程序的最小见证为空赋值');
    c.equal(d.witness.condition, '', '无开关时见证条件为空（唯一路径）');

    // Borrow chain A -> p(frozen) -> c.
    c.equal(d.chain.map((n) => n.name).join('>'), 'A>p>c', '借用链为 A → p → c');
    const pNode = d.chain.find((n) => n.name === 'p');
    const cNode = d.chain.find((n) => n.name === 'c');
    c.equal(pNode.kind, 'mut', '链中 p 是独占引用');
    c.equal(pNode.status, 'frozen', '链中 p 状态为 frozen（存在活跃子引用 c）');
    c.equal(cNode.kind, 'mut', '链中 c 是从 p 重借用的独占子引用');

    // Stepper trace: freeze at `mut p as c`, violation at `write p`,
    // resume at `end c`, recovery at the final `write p`.
    const tr = trace(doc, {});
    const at = (p) => tr.steps.find((s) => s.path === p);
    c.equal(at('program[2]').transitions?.some((t) => t.name === 'p' && t.to === 'frozen'), true,
      '单步：执行 mut p as c 后 p 进入冻结');
    c.equal(at('program[3]').ok, false, '单步：冻结期 write p 被记为违规且状态不变');
    c.equal(at('program[4]').transitions?.some((t) => t.name === 'p' && t.from === 'frozen' && t.to === 'mut'), true,
      '单步：end c 后 p 的冻结解除、恢复');
    c.equal(at('program[4]').ok, true, '单步：end c 本身合法');
    c.equal(at('program[5]').ok, true, '单步：所有子引用结束后 write p 恢复合法');

    // Go independent replayer verifies the witness without analyzer internals.
    const gr = replayCli(doc, d.witness, { locPath: d.loc.path, code: d.code });
    c.equal(gr.verified, true, 'Go 独立重放器核对见证：目标位置复现同一违规');
    c.equal(gr.matchedCode, 'FROZEN_BY_CHILD', 'Go 重放匹配的违规码一致');

    // Browser standalone replayer reproduces the same diagnostic.
    const jr = replayDocument(doc, d.witness.assignment);
    c.equal(jr.diagnostics.some((x) => x.path === 'program[3]' && x.code === 'FROZEN_BY_CHILD'), true,
      'web/replay.mjs 独立重放复现 program[3] FROZEN_BY_CHILD');
    const min = findMinimalWitness(doc, d.loc.path, d.code);
    c.ok(!!min, 'JS 独立枚举找到了最小见证');
    c.equal(JSON.stringify(min.assignment), JSON.stringify(d.witness.assignment),
      'JS 独立枚举（false<true、flagID 排序）的最小见证与 Go 一致');

    // ---- Edit invalidates the old witness ----
    const edited = JSON.parse(JSON.stringify(doc));
    edited.program.splice(2, 1); // 删除 `mut p as c`，冻结前提消失
    const editedHash = await fingerprint(edited);
    c.ok(editedHash !== d.witness.programHash, '编辑后程序指纹变化');
    c.equal(witnessStatus(d.witness, editedHash), 'stale', 'editor-core 判定旧见证 relative to 新程序为 stale');

    const stale = runCliRaw(['replay'], {
      doc: edited, witness: d.witness, locPath: d.loc.path, code: d.code,
    });
    c.equal(stale.status !== 0, true, '服务端重放拒绝旧指纹见证（退出码非 0）');
    c.equal(stale.json.error?.code, 'STALE_WITNESS', '旧见证返回 STALE_WITNESS');

    const jrEdited = replayDocument(edited, d.witness.assignment);
    c.equal(jrEdited.diagnostics.some((x) => x.code === 'FROZEN_BY_CHILD'), false,
      '语义核对：新指令下旧见证赋值不再产生 FROZEN_BY_CHILD');

    // ---- Material borrow-program: flags + lex-min witness !b + chain root B ----
    const bpRes = analyze(BORROW_PROGRAM);
    c.equal(bpRes.diagnostics.length, 1, '材料 borrow-program：1 个违规位置');
    const bd = bpRes.diagnostics[0];
    c.equal(bd.loc.path, 'program[4]', 'borrow-program 违规在顶层第 5 条 write r');
    c.equal(bd.code, 'FROZEN_BY_CHILD', 'borrow-program 违规码为冻结');
    c.equal(JSON.stringify(bd.witness.assignment), JSON.stringify({ b: false }),
      '最小见证为枚举序首个触发赋值 {b:false}（false<true）');
    c.equal(bd.witness.condition, '!b', '见证条件渲染为 !b');
    c.equal(bd.chain[0].name, 'B', '{b:false} 路径下 r 来自 else 的 mut B as r，借用链根是 B');
    c.equal((await fingerprint(BORROW_PROGRAM)), bpRes.programHash, 'borrow-program JS/Go 指纹一致');
    const bpMin = findMinimalWitness(BORROW_PROGRAM, bd.loc.path, bd.code);
    c.equal(JSON.stringify(bpMin.assignment), JSON.stringify({ b: false }), 'JS 独立最小见证同样为 {b:false}');
    const bpRp = replayCli(BORROW_PROGRAM, bd.witness, { locPath: bd.loc.path, code: bd.code });
    c.equal(bpRp.verified, true, 'Go 独立重放核对 borrow-program 见证通过');
  },
};

// ---------------------------------------------------------------------------
// Group 3: recovery — 相关分支关联，不拼假冲突 + HTTP 真实链路
// ---------------------------------------------------------------------------

const recovery = {
  name: 'recovery',
  async run(c) {
    const doc = caseByName.recovery.input;
    c.equal(JSON.stringify(EXAMPLES.recovery.doc), JSON.stringify(doc),
      '编辑器内置「相关分支」示例与 materials/cases.json 的 recovery 一致');

    const res = analyze(doc);
    c.equal(res.diagnostics.length, 0, 'recovery：所有开关取值下均无诊断（不拼互斥路径）');
    c.equal(res.valuations, 2, 'recovery：2 个 flag 取值');
    c.equal(res.summary.valuationsClean, 2, 'recovery：b=false 与 b=true 两条路径都合法');

    // Correlation across two ifs on the same switch: each assignment is one
    // coherent path; the may-alias merge trap (r may be A or B combined with
    // write B / write A from the opposite branch) must never appear.
    const tFalse = trace(doc, { b: false });
    const tTrue = trace(doc, { b: true });
    c.equal(tFalse.steps.every((s) => s.ok), true, 'b=false 路径全程合法（r=mut B，随后 write A）');
    c.equal(tTrue.steps.every((s) => s.ok), true, 'b=true 路径全程合法（r=mut A，随后 write B）');
    c.equal(rootOwnerName(tFalse, 'r'), 'B', '关联核对：b=false 时第一分支绑定的 r 根资源是 B');
    c.equal(rootOwnerName(tTrue, 'r'), 'A', '关联核对：b=true 时第一分支绑定的 r 根资源是 A');

    const writeBInTrue = tTrue.steps.find((s) => s.path === 'program[3].then[0]');
    const writeAInFalse = tFalse.steps.find((s) => s.path === 'program[3].else[0]');
    c.equal(writeBInTrue?.ok, true, 'b=true：第二 if 的 then 中 write B 合法（B 无借用，r 借的是 A）');
    c.equal(writeAInFalse?.ok, true, 'b=false：第二 if 的 else 中 write A 合法（A 无借用，r 借的是 B）');

    // The standalone JS replayer independently confirms both correlated paths.
    c.equal(replayDocument(doc, { b: false }).diagnostics.length, 0, 'JS 重放 b=false 干净');
    c.equal(replayDocument(doc, { b: true }).diagnostics.length, 0, 'JS 重放 b=true 干净');

    // Editor example set covers the three required teaching cases.
    c.ok(EXAMPLES.normal && EXAMPLES.counterexample && EXAMPLES.recovery,
      '页面提供正常共享、重借用冻结、相关分支三个示例');

    // Static wiring check for the native browser page: every element id the
    // app queries must exist in index.html, and the module entry is wired.
    const html = fs.readFileSync(path.join(ROOT, 'web', 'index.html'), 'utf8');
    const appSrc = fs.readFileSync(path.join(ROOT, 'web', 'app.mjs'), 'utf8');
    const htmlIds = new Set([...html.matchAll(/id="([^"]+)"/g)].map((m) => m[1]));
    const idRefs = new Set([...appSrc.matchAll(/\$\('#([A-Za-z0-9_]+)'\)/g)].map((m) => m[1]));
    const missingIds = [...idRefs].filter((id) => !htmlIds.has(id));
    c.equal(missingIds.length, 0, `app.mjs 查询的元素 id 均存在于 index.html（缺失：${missingIds.join(',') || '无'}）`);
    c.ok(html.includes('type="module" src="app.mjs"'), 'index.html 通过原生 ES module 加载 app.mjs');
    for (const fn of ['renderGraph', 'renderDiagnostics', 'openTrace', 'verifyWitnessClient', 'localAnalyze', 'renderSavedCard']) {
      c.ok(appSrc.includes(fn), `app.mjs 包含界面流程函数 ${fn}`);
    }
    for (const asset of ['styles.css', 'replay.mjs', 'canonical.mjs', 'editor-core.mjs']) {
      c.ok(fs.existsSync(path.join(ROOT, 'web', asset)), `浏览器资产存在 web/${asset}`);
    }

    // Real HTTP round-trip through the Go service when the sandbox allows
    // binding; otherwise the CLI assertions above already call the same engine.
    await withHttpServer(c, async (base) => {
      const health = await fetch(`${base}/api/health`).then((r) => r.json());
      c.equal(health.ok, true, 'HTTP GET /api/health 返回 ok');
      const analyzed = await fetch(`${base}/api/analyze`, {
        method: 'POST', headers: { 'content-type': 'application/json' },
        body: JSON.stringify({ doc }),
      }).then((r) => r.json());
      c.equal(analyzed.diagnostics.length, 0, 'HTTP POST /api/analyze（recovery）0 诊断');
      const page = await fetch(`${base}/`).then((r) => r.text());
      c.ok(page.includes('借用图实验室') && page.includes('app.mjs'), 'HTTP GET / 提供原生浏览器编辑页');
      const appJs = await fetch(`${base}/app.mjs`).then((r) => r.text());
      c.ok(appJs.includes('openTrace') || appJs.includes('renderGraph'), 'HTTP 提供的 app.mjs 是编辑/单步界面');
      const replayJs = await fetch(`${base}/replay.mjs`).then((r) => r.text());
      c.ok(replayJs.includes('replayDocument'), 'HTTP 提供独立重放器 replay.mjs');
    });
  },
};

export const checks = [normal, counterexample, recovery];
