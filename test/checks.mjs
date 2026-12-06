// test/checks.mjs —— 任务入口 task_support/run-checks.mjs 执行的真实实现检查。
//
// 三组检查分别对应 materials/cases.json 的 normal / counterexample / recovery：
// 所有断言都通过构建并运行 Go 核心二进制 `debuglab replay`（JSON over stdin/stdout），
// 不使用 Python，也不在 Node 里重新实现解释器。
import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const CACHE_DIR = path.join(os.tmpdir(), 'debuglab-check-cache');
const BIN = path.join(CACHE_DIR, 'debuglab');

let binPath = null;

function findGo() {
  if (process.env.DEBUGLAB_GO && fs.existsSync(process.env.DEBUGLAB_GO)) return process.env.DEBUGLAB_GO;
  const probes = [
    'go',
    '/opt/homebrew/bin/go',
    '/usr/local/go/bin/go',
    '/usr/lib/go/bin/go',
    path.join(os.homedir(), 'go', 'bin', 'go'),
    '/opt/homebrew/opt/go/libexec/bin/go',
  ];
  for (const g of probes) {
    if (g === 'go') {
      const r = spawnSync('go', ['version'], { encoding: 'utf8' });
      if (r.status === 0) return 'go';
    } else if (fs.existsSync(g)) {
      return g;
    }
  }
  throw new Error('找不到 Go 工具链（可设置 DEBUGLAB_GO 指向 go 可执行文件）');
}

function ensureBinary() {
  if (binPath) return binPath;
  if (fs.existsSync(BIN)) {
    binPath = BIN;
    return binPath;
  }
  fs.mkdirSync(CACHE_DIR, { recursive: true });
  const go = findGo();
  const env = {
    ...process.env,
    GOCACHE: path.join(CACHE_DIR, 'gocache'),
    GOPATH: path.join(CACHE_DIR, 'gopath'),
    GOTELEMETRY: 'off',
    GO111MODULE: 'on',
    GOTOOLCHAIN: 'local',
  };
  const build = spawnSync(go, ['build', '-o', BIN, './cmd/debuglab'], {
    cwd: ROOT, env, encoding: 'utf8', timeout: 240000,
  });
  if (build.status !== 0) {
    throw new Error('Go 核心构建失败：\n' + (build.stdout || '') + (build.stderr || ''));
  }
  binPath = BIN;
  return binPath;
}

function replayLog(log) {
  const bin = ensureBinary();
  const r = spawnSync(bin, ['replay'], {
    input: JSON.stringify(log),
    encoding: 'utf8',
    timeout: 60000,
  });
  if (r.status !== 0) {
    throw new Error('debuglab replay 失败（status=' + r.status + '）：\n' + (r.stderr || r.stdout));
  }
  return JSON.parse(r.stdout);
}

function replayExample(rel) {
  const log = JSON.parse(fs.readFileSync(path.join(ROOT, rel), 'utf8'));
  return { log, report: replayLog(log) };
}

const bySeq = (report) => Object.fromEntries(report.trace.map((e) => [e.seq, e]));
const globalValue = (snap, name) => (snap.globals.find((g) => g.name === name) || {}).value;

// ---------- normal：活动帧继续 f@1，之后的全局新调用进入 f@2 ----------
const normal = {
  name: 'normal',
  async run(c) {
    const { report } = replayExample('web/examples/recursion-replace.actions.json');
    c.ok(report.ok === true, '递归热替换脚本回放协议应成功');
    const t = bySeq(report);

    // 替换动作（第 9 条）发布 f@v2，并完成断点映射/悬置。
    const replaceEntry = t[9];
    c.equal(replaceEntry.result.replace.ok, true, 'f 替换为 f@v2 应成功');
    const mappings = replaceEntry.result.replace.mappings;
    c.equal((mappings.find((m) => m.bpId === 'bp-base') || {}).status, 'active',
      '结构唯一对应的断点应迁移到新版本并保持生效');
    c.equal((mappings.find((m) => m.bpId === 'bp-rec') || {}).status, 'suspended',
      '无法唯一映射的断点必须置为悬置，而不是挪到同一行');

    // 替换前一个动作（第 8 条）停在三层递归中：栈上全部是 f@v1。
    const before = t[8].snapshot;
    c.equal(before.stack.map((f) => f.versionId),
      ['fact#v1', 'fact#v1', 'fact#v1', '$main#v1'],
      '递归帧尚未退出时，已进入的帧必须全部显示旧版本 fact#v1');
    c.equal(before.stack[0].line, 5, '旧帧 PC 行号来自 f@v1 函数切片第 5 行');
    c.ok(before.stack[0].source.includes('n * fact(n - 1)'),
      '旧帧携带的源码快照必须是 v1 乘法函数体（不能把旧行号画到新源码上）');

    // 重绑并继续（第 11 条）：新全局调用进入 f@v2，旧 f@v1 帧仍在栈上。
    const afterNewCall = t[11].snapshot;
    c.equal(afterNewCall.stack[0].versionId, 'fact#v2',
      '替换后经全局名字发起的新调用必须进入 f@v2');
    c.equal(afterNewCall.pause.bpId, 'bp-rec', '用户确认重绑的断点应在 v2 语句身份上命中');
    c.ok(afterNewCall.stack.some((f) => f.versionId === 'fact#v1'),
      '已进入的旧栈帧必须继续保留 f@v1');
    const oldFrame = afterNewCall.stack.find((f) => f.versionId === 'fact#v1');
    c.ok(oldFrame.source.includes('n * fact'), '旧帧源码视图仍渲染 v1 代码');

    // 第 12 条命中映射到 v2 基例的断点（第 3 行 return 100）。
    c.equal(t[12].snapshot.pause.bpId, 'bp-base', 'bp-base 应在 f@v2 基例语句命中');
    c.equal(t[12].snapshot.stack[0].line, 3, 'v2 基例断点行号为新版本切片第 3 行');

    // 混合求值：旧 v1 乘法帧调用全局 fact 时拿到 v2 的基例返回 101，
    // 于是 2*101=202、3*202=606、4*606=2424。
    c.equal(report.final.state, 'finished', '脚本应正常执行结束');
    c.equal(globalValue(report.final, 'answer'), '2424',
      '旧帧用 v1 结构、新调用用 v2 语义，混合结果应为 2424');
  },
};

// ---------- counterexample：旧闭包保留 f@1 的函数体与捕获环境 ----------
const counterexample = {
  name: 'counterexample',
  async run(c) {
    const { report } = replayExample('web/examples/closure.actions.json');
    c.ok(report.ok === true, '闭包脚本回放协议应成功');
    const t = bySeq(report);

    // 第 3 条停在主程序 `let r = oldc(2)`（第 13 行），此时 oldc 已由 make@v1 创建。
    c.equal(t[3].snapshot.pause.bpId, 'bp-main-r', '应停在主程序调用旧闭包的语句');

    // 第 4 条把全局 make 替换为 v2（add 改为 x*y+100）。
    c.equal(t[4].result.replace.ok, true, 'make 替换为 make@v2 应成功');

    // 第 5 条步入 oldc：栈顶是 add 帧，但版本必须是创建闭包时的 make#v1。
    const intoOld = t[5].snapshot;
    const top = intoOld.stack[0];
    c.equal(top.displayName, 'add', '步入的是旧闭包的嵌套函数 add');
    c.equal(top.versionId, 'make#v1',
      '早先创建的闭包必须保留创建时引用的函数版本 make#v1，不受全局替换影响');
    c.equal(top.line, 3, '旧闭包 PC 指向 v1 的 `return x + y`（切片第 3 行）');
    c.ok(top.source.includes('return x + y'), '旧闭包函数体必须仍是 v1 加法');
    const capturedX = (top.captured || []).find((v) => v.name === 'x');
    c.ok(!!capturedX, '旧闭包必须显示捕获环境');
    c.equal(capturedX.value, '5', '捕获环境中的 x 必须仍是创建时的 5');
    const argY = (top.args || []).find((v) => v.name === 'y');
    c.equal(argY.value, '2', '调用参数 y=2');

    // 最终：旧闭包 r=5+2=7；替换后新建的 newc 走 make@v2，r2=7*2+100=114。
    c.equal(report.final.state, 'finished', '闭包脚本应执行结束');
    c.equal(globalValue(report.final, 'r'), '7', '旧闭包 oldc(2) 必须仍按 v1 体与捕获环境得到 7');
    c.equal(globalValue(report.final, 'r2'), '114', '新版本创建的闭包应按 v2 得到 114');
    const oldc = report.final.globals.find((g) => g.name === 'oldc');
    const newc = report.final.globals.find((g) => g.name === 'newc');
    c.equal(oldc.versionId, 'make#v1', '全局变量 oldc 的函数值仍引用 make#v1');
    c.equal(newc.versionId, 'make#v2', '全局变量 newc 引用新版本 make#v2');
  },
};

// ---------- recovery：语法错误的新版本被拒绝，旧程序可继续单步 ----------
const recovery = {
  name: 'recovery',
  async run(c) {
    const source = [
      'fn f(n) {',
      '  if (n <= 1) {',
      '    return 1;',
      '  }',
      '  return n * f(n - 1);',
      '}',
      '',
      'let a = f(3);',
      '',
    ].join('\n');
    const brokenSyntax = 'fn f(n {\n  return n + 2;\n}'; // 缺少右括号
    const notAFunction = 'syntax-error'; // 根本不是 fn 声明

    const log = {
      schema: 'debuglab-actions/1',
      name: 'recovery-check',
      actions: [
        { type: 'load', source },
        { type: 'addBreakpoint', id: 'bp-f-rec', fnName: 'f', line: 5 },
        { type: 'step', mode: 'continue' }, // 停在 f(3) 的递归语句
        { type: 'replaceFunction', name: 'f', source: brokenSyntax },
        { type: 'replaceFunction', name: 'f', source: notAFunction },
        { type: 'step', mode: 'continue' }, // 旧 v1 继续递归，命中 f(2)
        { type: 'step', mode: 'continue' }, // 旧 v1 跑完，a = 3! = 6
      ],
    };
    const report = replayLog(log);
    const t = bySeq(report);

    // 第一次坏替换：业务结果失败且带语法错误信息。
    const bad1 = t[4].result;
    c.equal(bad1.ok, false, '语法错误的新版本必须被拒绝发布');
    c.ok(/语法错误|期望|非法|缺少/.test(bad1.message || ''), '拒绝原因应包含语法诊断：' + bad1.message);

    // 第二次“syntax-error”同样拒绝。
    c.equal(t[5].result.ok, false, '非函数源码必须被拒绝');

    // 两次失败后：版本链仍只有 f#v1，活栈帧仍是旧版本且停在语句边界。
    const afterReject = t[5].snapshot;
    const group = afterReject.versions.find((g) => g.name === 'f');
    c.ok(!!group, '版本表中仍应有函数 f');
    c.equal(group.versions.length, 1, '拒绝坏版本后版本链不得增加');
    c.equal(group.currentId, 'f#v1', '全局名字仍指向旧版本 f#v1');
    c.equal(afterReject.state, 'paused', '当前程序必须仍处于可单步的暂停状态');
    c.equal(afterReject.stack.map((f) => f.versionId), ['f#v1', '$main#v1'],
      '递归活帧与主帧必须原样保留');
    c.equal(afterReject.stack[0].line, 5, '旧帧 PC 仍在 v1 递归语句行');

    // 继续单步：先命中 f(2) 的同一旧断点，证明旧程序完全可继续。
    const nextPause = t[6].snapshot;
    c.equal(nextPause.pause.bpId, 'bp-f-rec', '旧版本断点应继续命中');
    c.equal(nextPause.stack[0].versionId, 'f#v1', '继续执行的仍是旧版本帧');
    const nArg = (nextPause.stack[0].args || []).find((a) => a.name === 'n');
    c.equal(nArg.value, '2', '旧递归应推进到 n=2');

    // 再继续跑完：a = 6（v1 阶乘），坏版本从未影响程序。
    c.equal(t[7].snapshot.state, 'finished', '旧程序应能执行到结束');
    c.equal(globalValue(t[7].snapshot, 'a'), '6', '旧程序结果必须仍是 f(3)=6');
    c.equal(report.final.versions.find((g) => g.name === 'f').versions.length, 1,
      '整个检查结束后仍只有 f#v1');
  },
};

export const checks = [normal, counterexample, recovery];
