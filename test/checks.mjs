// test/checks.mjs —— 任务要求的真实实现检查入口。
//
// 运行方式（仓库根目录）：node task_support/run-checks.mjs
//
// 本文件会：
//   1. 用 `go build` 把仓库里的 Go 服务编译成临时二进制（不使用任何解析生成器）；
//   2. 优先以 HTTP 方式启动真实本地服务并调用 /api/*，同时校验原生 JS 页面资源；
//   3. 若运行环境禁止 loopback 绑定（如受限沙箱 EPERM），自动回退到同一二进制的
//      `stdio` JSON-RPC 传输——它调用的是同一套 Service / 构表 / 解析代码；
//   4. 导出 normal / counterexample / recovery 三组检查，每组都对真实实现断言。
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import net from 'node:net';
import { spawn, spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const workDir = path.join(os.tmpdir(), 'lrlab-check');
fs.mkdirSync(workDir, { recursive: true });
const binPath = path.join(workDir, process.platform === 'win32' ? 'lrlab-check.exe' : 'lrlab-check-bin');

const goEnv = {
  ...process.env,
  GOTOOLCHAIN: 'local',
  GO111MODULE: 'on',
  GOCACHE: process.env.GOCACHE || path.join(os.tmpdir(), 'lrlab-go-cache'),
  GOPATH: process.env.GOPATH || path.join(os.tmpdir(), 'lrlab-gopath'),
};

function sleep(ms) { return new Promise(r => setTimeout(r, ms)); }

function buildServerBinary() {
  const r = spawnSync('go', ['build', '-o', binPath, '.'], {
    cwd: repoRoot, env: goEnv, encoding: 'utf8', timeout: 170000,
  });
  if (r.status !== 0) {
    console.error(r.stdout || '');
    console.error(r.stderr || '');
    throw new Error('go build 失败，无法对真实 Go 实现执行检查');
  }
}

function pickFreePort() {
  return new Promise((resolve) => {
    const srv = net.createServer();
    srv.on('error', () => resolve(null));
    srv.listen(0, '127.0.0.1', () => {
      const port = srv.address().port;
      srv.close(() => resolve(port));
    });
  });
}

const children = [];
function trackChild(child) { children.push(child); child.unref?.(); return child; }
process.on('exit', () => { for (const c of children) { try { c.kill('SIGKILL'); } catch { /* ignore */ } } });

function makeHttpClient(port, child) {
  const base = `http://127.0.0.1:${port}`;
  async function post(p, body) {
    const res = await fetch(base + p, {
      method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body),
    });
    const data = await res.json();
    if (!res.ok || data.ok === false) throw new Error(`${p} 失败: ${data.error || res.status}`);
    return data;
  }
  return {
    kind: 'http', base, child,
    async analyze(body) { return (await post('/api/analyze', body)).analysis; },
    async parseStart(body) { return (await post('/api/parse/start', body)).session; },
    async parseStep(body) { return (await post('/api/parse/step', body)).session; },
    async getText(p) { const res = await fetch(base + p); return { status: res.status, text: await res.text() }; },
    async close() { try { child.kill(); } catch { /* ignore */ } },
  };
}

function makeStdioClient(child) {
  let buf = '';
  let nextId = 1;
  const pending = new Map();
  child.stdout.on('data', (chunk) => {
    buf += chunk.toString();
    let nl;
    while ((nl = buf.indexOf('\n')) >= 0) {
      const line = buf.slice(0, nl).trim();
      buf = buf.slice(nl + 1);
      if (!line) continue;
      let msg;
      try { msg = JSON.parse(line); } catch { continue; }
      const p = pending.get(msg.id);
      if (!p) continue;
      pending.delete(msg.id);
      if (msg.ok) p.resolve(msg.data);
      else p.reject(new Error(msg.error || 'stdio error'));
    }
  });
  child.stderr.on('data', (d) => { /* 保留 Go 侧日志在子进程 stderr，不污染检查输出 */ });
  child.on('exit', (code) => {
    for (const [, p] of pending) p.reject(new Error('stdio 服务进程退出 code=' + code));
    pending.clear();
  });
  function call(method, payload) {
    const id = 'req-' + (nextId++);
    return new Promise((resolve, reject) => {
      pending.set(id, { resolve, reject });
      child.stdin.write(JSON.stringify({ id, method, payload }) + '\n');
    });
  }
  return {
    kind: 'stdio',
    async analyze(body) { return (await call('analyze', body)).analysis; },
    async parseStart(body) { return (await call('parseStart', body)).session; },
    async parseStep(body) { return (await call('parseStep', body)).session; },
    async getText() { return null; },
    async close() { try { child.kill('SIGKILL'); } catch { /* ignore */ } },
  };
}

async function createClient() {
  buildServerBinary();
  const port = await pickFreePort();
  if (port) {
    const child = trackChild(spawn(binPath, [], {
      env: { ...goEnv, PORT: String(port) }, stdio: ['ignore', 'ignore', 'pipe'],
    }));
    let stderrTail = '';
    child.stderr.on('data', d => { stderrTail += d.toString().slice(-2000); });
    const deadline = Date.now() + 25000;
    while (Date.now() < deadline) {
      if (child.exitCode !== null) {
        console.error('HTTP 服务提前退出：', stderrTail);
        break;
      }
      try {
        const res = await fetch(`http://127.0.0.1:${port}/api/examples`);
        if (res.ok) return makeHttpClient(port, child);
      } catch { /* 尚未就绪 */ }
      await sleep(250);
    }
    try { child.kill(); } catch { /* ignore */ }
  }
  // 回退：同一二进制的 stdio 传输（相同 Service / 引擎代码）。
  const stdioChild = trackChild(spawn(binPath, ['stdio'], {
    env: goEnv, stdio: ['pipe', 'pipe', 'pipe'],
  }));
  const client = makeStdioClient(stdioChild);
  await client.analyze({ rules: ['S->A', 'A->epsilon'] }); // 预热/握手
  console.log('(checks: loopback 绑定不可用或 HTTP 未就绪，使用 Go 二进制 stdio 传输)');
  return client;
}

const client = await createClient();
let closed = false;
async function closeClient() {
  if (closed) return;
  closed = true;
  await client.close();
}

/* ---------------- 解析驱动辅助 ---------------- */
async function advance(client, s, choose) {
  if (s.status === 'await_choice') {
    const key = choose ? choose(s.conflict.cellKey, s.conflict.candidates) : '';
    if (!key) return s;
    return client.parseStep({ sessionId: s.sessionId, choiceKey: key });
  }
  return client.parseStep({ sessionId: s.sessionId, choiceKey: '' });
}

async function drive(client, body, choose) {
  let s = await client.parseStart(body);
  for (let i = 0; i < 400; i++) {
    s = await advance(client, s, choose);
    if (s.status === 'accepted' || s.status === 'error') return { final: s, paused: null };
    if (s.status === 'await_choice' && !choose) return { final: null, paused: s };
  }
  throw new Error('解析步进超过 400 步，疑似不收敛');
}

function loadCases() {
  return JSON.parse(fs.readFileSync(path.join(repoRoot, 'materials', 'cases.json'), 'utf8'));
}
function caseByName(name) {
  const c = loadCases().cases.find(x => x.name === name);
  if (!c) throw new Error('materials/cases.json 缺少用例 ' + name);
  return c;
}

/* ================= 检查组：normal ================= */
const normal = {
  name: 'normal',
  async run(c) {
    const tc = caseByName('normal');
    const input = tc.input; // { rules: [字符串...] } —— 材料约定的扁平 JSON 输入

    // 真实页面同样会加载并服务的原生 JS 资源（HTTP 传输时校验）。
    if (client.kind === 'http') {
      const page = await client.getText('/');
      c.equal(page.status, 200, 'GET / 应返回 200');
      c.ok(page.text.includes('LR 状态合并实验室'), '首页应包含页面标题');
      c.ok(page.text.includes('/app.js'), '首页应引用原生 JS /app.js');
      const appjs = await client.getText('/app.js');
      c.equal(appjs.status, 200, 'GET /app.js 应返回 200');
      c.ok(appjs.text.includes('cellKey') && appjs.text.includes('localStorage'),
        'app.js 应包含按身份键恢复选择的逻辑');
      const css = await client.getText('/styles.css');
      c.equal(css.status, 200, 'GET /styles.css 应返回 200');
    }

    // 1) 构表：规范 LR(1) 无冲突，14 个状态；LALR 13 个状态。
    const an = await client.analyze(input);
    c.equal(an.status, 'complete', 'normal 文法构表必须 complete（不得触发上限）');
    c.equal(an.lr1.stateCount, 14, '规范 LR(1) 应有 14 个项目集状态');
    c.equal(an.lalr.stateCount, 13, '按 LR(0) 核合并后应有 13 个 LALR 状态');
    c.equal(an.lr1.shiftReduceConflicts.length, 0, 'LR(1) 不应有移进/归约冲突');
    c.equal(an.lr1.reduceReduceConflicts.length, 0, 'LR(1) 不应有归约/归约冲突');

    // 2) 仅合并后新增：d、e 各一对归约/归约，候选为 A->c(r4) 与 B->c(r5)。
    const mn = an.mergeOnlyConflicts;
    c.equal(mn.length, 2, '合并新增冲突对应 d、e 两格');
    c.equal(mn.map(x => x.terminal).sort(), ['d', 'e'], '新增冲突终端应为 d 与 e');
    for (const cf of mn) {
      c.equal(cf.kind, 'reduce-reduce', '新增冲突必须是归约/归约对');
      c.equal(cf.classification, 'merge-new', '动作对应标记必须为 merge-new');
      c.ok(cf.mergeNew === true, 'mergeNew 标志为 true');
      const pids = [cf.actionA.prodId, cf.actionB.prodId].sort();
      c.equal(pids, ['r4', 'r5'], '冲突双方必须是 A->c 与 B->c（DSL 生成 ID r4/r5）');
      c.equal(cf.sources.length, 2, '每个合并格应能回到两个贡献原 LR(1) 状态');
      for (const src of cf.sources) {
        c.equal(src.actions.length, 1, `原状态 ${src.label} 的 ${cf.terminal} 格应只有一个动作`);
        c.equal(src.hasPair, false, '该动作对不应在任何单个原格共存');
      }
      // 合并表自身的格确实保留两个候选。
      const cell = an.lalr.action[String(cf.stateId)][cf.terminal];
      c.equal(cell.length, 2, 'LALR 冲突格 ACTION 必须保留完整候选集合');
      c.equal(cell.map(a => a.prodId).sort(), ['r4', 'r5'], 'LALR 格候选为 r4/r5');
      // 溯源：合并项目的前瞻能回到原状态与产生式来源。
      const st = an.lalr.states.find(s => s.id === cf.stateId);
      const item = st.items.find(i => i.prodId === 'r4' && i.dot === 1);
      c.ok(!!item, '合并状态应含 r4@1（A->c.）项目');
      const provD = item.provenance.find(p => p.la === cf.terminal || p.la === (cf.terminal === 'd' ? 'd' : 'e'));
      c.ok(!!provD && provD.sources.length >= 1, '合并前瞻必须带 LR(1) 原状态/产生式溯源');
    }

    // 3) 两张表交叉核对：LR(1) 中 d 上的归约分散在两个不同状态，各归约一个产生式。
    const dReduce = {};
    for (const [sid, cells] of Object.entries(an.lr1.action)) {
      for (const a of (cells.d || [])) if (a.kind === 'reduce') dReduce[sid] = a.prodId;
    }
    c.equal(Object.keys(dReduce).length, 2, 'LR(1) d 格有两个分散的归约状态');
    c.equal(Object.values(dReduce).sort(), ['r4', 'r5'], '两个原格分别归约 r4 与 r5');

    // 4) 解析回放：LALR 在 a c d 的 d 格停下，给出两个候选，绝不自动选第一个。
    const body = { ...input, tokens: ['a', 'c', 'd'], mode: 'lalr' };
    const paused = await drive(client, body, null);
    c.ok(paused.paused, 'LALR 解析必须停在冲突格');
    c.equal(paused.paused.status, 'await_choice', '会话状态为 await_choice');
    c.equal(paused.paused.conflict.terminal, 'd', '停在 d 格');
    c.equal(paused.paused.conflict.candidates.length, 2, '冲突格给出两个候选');
    c.ok(paused.paused.conflict.candidates.some(a => a.key === 'reduce|r4'), '候选含 reduce|r4');
    c.ok(paused.paused.conflict.candidates.some(a => a.key === 'reduce|r5'), '候选含 reduce|r5');

    // 人工选择上下文正确的 A->c（a c d = a A d）后接受。
    const okRun = await drive(client, body, (_key, cands) =>
      cands.some(a => a.key === 'reduce|r4') ? 'reduce|r4' : '');
    c.equal(okRun.final.status, 'accepted', '选择 A->c 后 a c d 应被接受');
    c.ok(okRun.final.steps.some(st => st.kind === 'reduce' && st.action && st.action.prodId === 'r4'),
      '回放记录应包含 r4 归约');
    c.ok(okRun.final.steps.some(st => st.kind === 'accept'), '回放记录应以 accept 结束');

    // 选错 B->c 会走到后续空格里报错，而不是被默认优先级悄悄纠正。
    const badRun = await drive(client, body, () => 'reduce|r5');
    c.equal(badRun.final.status, 'error', '在 a c d 上下文选 B->c 应在后续格报错');

    // 同一输入走规范 LR(1) 表：无冲突，一路接受。
    const lr1Run = await drive(client, { ...body, mode: 'lr1' }, null);
    c.equal(lr1Run.final.status, 'accepted', 'LR(1) 表解析 a c d 应无冲突接受');

    // 5) 编辑文法后按项目集身份恢复：新增一条可达 S->z，DSL 既有规则 id 不变，
    //    但新状态先于合并组分配，数字状态号应位移；身份键 cellKey 必须仍能对应。
    const edited = { rules: [...input.rules, 'S->z'] };
    const an2 = await client.analyze(edited);
    const oldKey = mn[0].cellKey;
    const match = an2.lalr.mergeOnlyConflicts.find(x => x.cellKey === oldKey);
    c.ok(!!match, '编辑后旧冲突格的项目集身份键应仍能对应');
    const oldStateId = mn[0].stateId;
    c.ok(match.stateId !== oldStateId,
      `数字状态号必须位移（旧=${oldStateId} 新=${match.stateId}），证明恢复不依赖旧编号`);

    // 实质性改动 A->c 的点/右部后，旧身份键不得误绑到新状态。
    const changed = { rules: [...input.rules.slice(0, 4), 'A->c x', input.rules[5]] };
    const an3 = await client.analyze(changed);
    c.ok(!(an3.lalr.mergeOnlyConflicts || []).some(x => x.cellKey === oldKey),
      '产生式实质改变后旧 cellKey 不应再匹配（不能误绑新状态）');
  },
};

/* ================= 检查组：counterexample ================= */
const counterexample = {
  name: 'counterexample',
  async run(c) {
    const tc = caseByName('counterexample');
    const input = tc.input; // { rules: ["E->E + E", "E->id"] }

    const an = await client.analyze(input);
    c.equal(an.status, 'complete', '反例文法构表应 complete');
    c.ok(an.lr1.shiftReduceConflicts.length >= 1, '规范 LR(1) 表本就存在移进/归约冲突');
    const srPlus = an.lr1.shiftReduceConflicts.find(
      cf => cf.terminal === '+' && (cf.actionA.prodId === 'r0' || cf.actionB.prodId === 'r0'));
    c.ok(!!srPlus, 'LR(1) 的 + 格必须有 E->E+E(r0) 与移进的 SR 对');
    c.equal(srPlus.kind, 'shift-reduce', '该对类型为移进/归约');

    // 合并不得把这个原有冲突标成新引入。
    c.equal(an.lalr.mergeOnlyConflicts.length, 0, 'E->E+E 文法没有“仅合并后新增”的冲突对');
    const lalrSR = an.lalr.conflicts.find(cf =>
      cf.kind === 'shift-reduce' && cf.terminal === '+' && cf.classification === 'original');
    c.ok(!!lalrSR, 'LALR 表中同一 SR 对应标记为 original');
    c.ok(lalrSR.sources.some(s => s.hasPair), '至少一个贡献原 LR(1) 格同时包含该动作对');

    // 解析回放必须停在冲突格，候选包含移进与归约，且选择归约后可完成。
    const body = { ...input, tokens: ['id', '+', 'id', '+', 'id'], mode: 'lr1' };
    const paused = await drive(client, body, null);
    c.ok(paused.paused, '歧义表达式解析应停在 LR(1) 冲突格');
    c.equal(paused.paused.conflict.terminal, '+', '冲突前瞻为 +');
    const keys = paused.paused.conflict.candidates.map(a => a.key);
    c.ok(keys.some(k => k.startsWith('shift|')), '候选包含移进');
    c.ok(keys.includes('reduce|r0'), '候选包含归约 E->E+E');

    const reduced = await drive(client, body, () => 'reduce|r0');
    c.equal(reduced.final.status, 'accepted', '显式选择归约（左结合）后回放应接受');
    c.ok(reduced.final.steps.some(st => st.kind === 'reduce' && st.action && st.action.prodId === 'r0'),
      '回放记录了 r0 归约动作');
  },
};

/* ================= 检查组：recovery ================= */
const recovery = {
  name: 'recovery',
  async run(c) {
    const tc = caseByName('recovery');
    const input = tc.input; // { rules: ["S->A","A->a A","A->epsilon"], tokens: [] }
    c.equal(Array.isArray(input.tokens) && input.tokens.length === 0, true, '材料 recovery 用例为空 token 序列');

    const an = await client.analyze(input);
    c.equal(an.status, 'complete', 'ε/递归文法构表应 complete，不触上限');
    c.equal(an.lr1.shiftReduceConflicts.length + an.lr1.reduceReduceConflicts.length, 0,
      'recovery 文法应无冲突');

    // ε 产生式正确收敛：I0 中 r2 = A->ε 是完整项目且前瞻为 EOF。
    const i0 = an.lr1.states[0];
    const eps = i0.items.find(i => i.prodId === 'r2');
    c.ok(!!eps, 'I0 应包含 r2(A->epsilon) 项目');
    c.ok(eps.epsilon && eps.complete, 'r2 应被识别为 ε 完整项目');
    c.equal(eps.lookaheads.length, 1, 'ε 项目前瞻集合收敛为一个');
    c.equal(eps.lookaheads[0], '$', 'ε 项目前瞻应为系统 EOF $');

    // 空输入逐步解析应接受，且包含一次弹出 0 个符号的 ε 归约。
    const body = { ...input, mode: 'lalr' };
    const run = await drive(client, body, null);
    c.equal(run.final.status, 'accepted', '空 token 序列必须被接受（ε 闭包正确）');
    const epsStep = run.final.steps.find(st => st.kind === 'reduce' && st.action && st.action.prodId === 'r2');
    c.ok(!!epsStep, '回放应执行 A->ε 归约');
    c.equal(epsStep.popCount, 0, 'ε 归约弹出符号数为 0');
    c.ok(run.final.steps.some(st => st.kind === 'accept'), '空输入回放以接受结束');

    // 间接 nullable 链与左递归的额外样例（内置 nullable-chain 同款结构）。
    const chain = {
      terminals: ['a', 'b', 'c'], nonterminals: ['S', 'A', 'B', 'C'], start: 'S',
      rules: [
        { id: 'n-s', lhs: 'S', rhs: ['A', 'B'] },
        { id: 'n-a1', lhs: 'A', rhs: ['a'] },
        { id: 'n-a2', lhs: 'A', rhs: [] },
        { id: 'n-b', lhs: 'B', rhs: ['C'] },
        { id: 'n-c1', lhs: 'C', rhs: [] },
        { id: 'n-c2', lhs: 'C', rhs: ['c'] },
      ],
      tokens: [],
    };
    const chainRun = await drive(client, { ...chain, mode: 'lalr' }, null);
    c.equal(chainRun.final.status, 'accepted', '间接 nullable 链 S->AB（B=>C=>ε）空输入应接受');
    const chainAC = await drive(client, { ...chain, tokens: ['a', 'c'], mode: 'lalr' }, null);
    c.equal(chainAC.final.status, 'accepted', '间接 nullable 链 [a,c] 应接受');

    // 重复刷新/重复构建不无限生成同一项目集：两次构建状态身份序列一致。
    const anA = await client.analyze(input);
    const anB = await client.analyze(input);
    c.equal(anA.lr1.stateCount, anB.lr1.stateCount, '重复构建状态数一致');
    c.equal(anA.lr1.states.map(s => s.key), anB.lr1.states.map(s => s.key),
      '重复构建的项目集身份序列必须完全一致（确定性去重收敛）');

    // 最后一组结束时关闭共享服务进程，避免 worker 挂住。
    await closeClient();
  },
};

export const checks = [normal, counterexample, recovery];
