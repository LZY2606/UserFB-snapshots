// test/checks.mjs —— 由 task_support/run-checks.mjs 以 Node ESM 运行。
//
// 这里不模拟应用逻辑，而是驱动真实实现：
//   1. 运行 Go 的 cmd/selftest：它用 net/http/httptest（不监听端口）
//      驱动 internal/web 里与浏览器完全相同的 HTTP handler 和解释器；
//   2. 直接 import 浏览器使用的纯逻辑模块 model.js 做断言。
// 真实浏览器的手工演示步骤见 docs/browser-demo.md。
import {spawnSync} from 'node:child_process';
import {fileURLToPath, pathToFileURL} from 'node:url';
import path from 'node:path';
import assert from 'node:assert/strict';

const here = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(here, '..');

function runSelftest() {
  const r = spawnSync('go', ['run', './cmd/selftest'], {
    cwd: repoRoot,
    encoding: 'utf8',
    timeout: 180000,
    maxBuffer: 1048576,
  });
  if (r.status !== 0) {
    assert.fail('cmd/selftest 运行失败：\n' + (r.stderr || r.stdout));
  }
  return JSON.parse(r.stdout);
}

const facts = runSelftest();
const model = await import(pathToFileURL(path.join(repoRoot, 'internal/web/assets/model.js')).href);

// 构造一个包含“旧帧 + 新版本”的合成快照，验证前端纯逻辑的核心判定。
const syntheticSnapshot = {
  compilations: [
    {id: 1, fnName: 'f', label: 'f@1', current: false, version: 1, lines: ['fn f(){', 'return 1;', '}'], stmts: [{stmt: 7, path: '0', line: 2, kind: 'return', lineText: 'return 1;'}]},
    {id: 2, fnName: 'f', label: 'f@2', current: true, version: 2, lines: ['fn f(){', 'return 100;', '}'], stmts: [{stmt: 12, path: '0', line: 2, kind: 'return', lineText: 'return 100;'}]},
  ],
  frames: [
    {index: 0, fnName: '', label: '主程序', compId: 0, line: 0, lines: ['main'], scopes: []},
    {index: 1, fnName: 'f', label: 'f@1', compId: 1, line: 2, col: 3, scopes: []},
  ],
  breakpoints: [
    {id: 1, fnName: 'f', compId: 1, version: 1, stmt: 7, path: '0', line: 2, kind: 'return', state: 'active'},
    {id: 2, fnName: 'f', compId: 1, version: 2, stmt: 0, path: '', line: 2, kind: 'return', state: 'suspended', targetCompId: 2, candidates: [{stmt: 12, path: '0', line: 2, kind: 'return', lineText: 'return 100;'}]},
  ],
};

export const checks = [
  {
    name: 'normal',
    async run(c) {
      const n = facts.normal;
      // 递归帧未退出时替换：旧帧 f@1 + 新调用 f@2 混合计算为 201。
      c.equal(n.mixedOutput, ['201'], '递归热替换应得到新旧帧混合结果 201');
      // 全新程序替换后，从全局名字发起的新调用整体进入 f@2 → 300。
      c.equal(n.freshOutput, ['300'], '替换后新全局调用应整体进入新版本得到 300');
      // 动作脚本可重放，结果与原会话一致。
      c.equal(n.replayOutput, n.mixedOutput, '重放结果应与原会话一致');
      // 同构替换：断点按语句身份自动迁移；结构变化：悬置后人工确认。
      c.equal(n.migratedCount, 1, '同构替换应自动迁移一个断点');
      c.equal(n.suspendedCount, 0, '同构替换不应产生悬置断点');
      c.equal(n.rep3Suspended, 1, '结构性删除语句后断点应悬置');
      c.equal(n.suspendedBpState, 'suspended', '悬置断点状态正确');
      c.ok(n.suspendedCandidates >= 1, '悬置断点必须给出候选语句供确认');
      c.equal(n.confirmedState, 'active', '人工确认后断点重新激活');
      c.ok(n.confirmedCompId !== n.f1Id, '确认后断点绑定到新版本');
      // 版本身份：发布产生新版本 ID，存活帧仍记录旧版本 compId。
      c.ok(n.f1Id !== n.f2Id, '替换应分配新的函数版本 ID');
      c.equal(n.activeFramesAfter[0].compId, n.f1Id, '存活旧帧必须继续绑定 f@1');

      // 前端纯逻辑：旧帧必须取自己版本的源码，而不是当前最新版本。
      const oldFrame = syntheticSnapshot.frames[1];
      const fs = model.frameSource(syntheticSnapshot, oldFrame);
      c.equal(fs.label, 'f@1', '帧源码视图必须使用帧自己的版本标签');
      c.ok(fs.lines.includes('return 1;'), '帧源码视图必须显示旧版本代码');
      c.ok(!fs.lines.includes('return 100;'), '帧源码视图不得显示新版本代码');
      const mm = model.activeVersionMismatch(syntheticSnapshot);
      c.equal(mm.length, 1, '前端应识别出一个版本错位的存活帧');
      c.equal(mm[0].currentLabel, 'f@2', '错位帧的当前全局绑定应为 f@2');
    },
  },
  {
    name: 'counterexample',
    async run(c) {
      const x = facts.counterexample;
      // 早先创建的闭包保留 g@1 的函数体：替换全局名后仍输出 42 而非 1040。
      c.equal(x.closureOutput, ['42'], '旧闭包必须保留创建时的函数版本');
      // 嵌套函数闭包保留捕获环境（外层参数 x）。
      c.equal(x.nestedClosureOutput, ['11'], '嵌套闭包必须保留捕获的词法环境');
      // 前端分组逻辑能区分活动与悬置断点。
      const grouped = model.groupBreakpoints(syntheticSnapshot);
      c.equal(grouped.active.length, 1, '应识别一个活动断点');
      c.equal(grouped.suspended.length, 1, '应识别一个悬置断点');
      c.ok(model.needsConfirm(grouped.suspended[0]), '悬置断点需要用户确认');
    },
  },
  {
    name: 'recovery',
    async run(c) {
      const r = facts.recovery;
      // 语法错误草稿：预检与发布都被拒绝。
      c.equal(r.checkOK, false, '语法错误草稿预检必须失败');
      c.ok(r.checkError.includes('语法错误'), '预检应返回语法错误信息');
      c.equal(r.badReplaceStatus, 400, '发布语法错误版本应返回 HTTP 400');
      c.equal(r.badReplaceOK, false, '语法错误版本不得发布');
      // 语义错误（未定义名字）同样被拒绝。
      c.equal(r.semStatus, 400, '语义错误草稿也必须被拒绝');
      c.ok(r.semError.includes('未定义的名字'), '应报告未定义名字');
      // 当前程序不受影响，继续单步得到旧版本结果。
      c.equal(r.continuedOutput, ['1'], '拒绝错误版本后旧程序应可继续并输出 1');
      // 重置到错误源码不能破坏现有会话。
      c.equal(r.resetStatus, 400, '重置到错误源码应被拒绝');
      c.equal(r.resetOK, false, '错误重置不得返回成功');
      c.equal(r.stillStatus, 'terminated', '被拒绝后原会话状态保持不变');
      // 前端重放脚本校验：格式不对应抛错，而不是静默接受。
      let threw = false;
      try {
        model.parseReplayScript('{"schema": 9}');
      } catch {
        threw = true;
      }
      c.ok(threw, '格式错误的重放脚本必须被拒绝');
    },
  },
];
