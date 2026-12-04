// test/checks.mjs —— 文档宏安全工作台的真实实现检查。
//
// 由 task_support/run-checks.mjs 以 worker 方式加载：
//   node task_support/run-checks.mjs
//
// 三个检查组与 materials/cases.json 一一对应，每组都：
//   1. 用标准库 Go 工具链把 ./cmd/workbench 构建为临时二进制（无第三方依赖）；
//   2. 调用真实二进制的 `check <场景>` 子命令，在独立临时工作区中运行
//      真实的 Go 解释器、计划校验、批准绑定与文件事务；
//   3. 用 c.equal / c.ok 对返回的证据做断言。
//
// 不依赖网络、不依赖浏览器、不占用端口。

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {fileURLToPath} from 'node:url';
import {spawnSync} from 'node:child_process';

const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const cacheDir = path.join(process.env.TMPDIR || os.tmpdir(), 'macrobench-check');
fs.mkdirSync(cacheDir, {recursive: true});
const binPath = path.join(cacheDir, process.platform === 'win32' ? 'macrobench.exe' : 'macrobench');

function findGo() {
  if (process.env.GO_BIN && fs.existsSync(process.env.GO_BIN)) return process.env.GO_BIN;
  const candidates = ['/opt/homebrew/bin/go', '/usr/local/go/bin/go', '/usr/bin/go'];
  for (const c of candidates) {
    if (fs.existsSync(c)) return c;
  }
  const which = spawnSync('which', ['go'], {encoding: 'utf8'});
  if (which.status === 0 && which.stdout.trim()) return which.stdout.trim();
  return 'go'; // 交给 PATH
}

let buildPromise = null;
function ensureBinary() {
  if (buildPromise) return buildPromise;
  buildPromise = new Promise((resolve, reject) => {
    const go = findGo();
    const env = {
      ...process.env,
      GOCACHE: process.env.GOCACHE || path.join(cacheDir, 'gocache'),
      GOPATH: process.env.GOPATH || path.join(cacheDir, 'gopath'),
      GOTELEMETRY: 'off',
      GOTOOLCHAIN: 'local',
      GO111MODULE: 'on',
      CGO_ENABLED: process.platform === 'darwin' ? '0' : process.env.CGO_ENABLED || '0',
    };
    const r = spawnSync(go, ['build', '-o', binPath, './cmd/workbench'], {
      cwd: repoRoot, env, encoding: 'utf8', timeout: 180000,
    });
    if (r.status !== 0) {
      reject(new Error('go build 失败:\n' + (r.stdout || '') + (r.stderr || '')));
      return;
    }
    if (!fs.existsSync(binPath)) {
      reject(new Error('构建结束但二进制不存在: ' + binPath));
      return;
    }
    resolve(binPath);
  });
  return buildPromise;
}

async function runScenario(name) {
  const bin = await ensureBinary();
  const r = spawnSync(bin, ['check', name], {encoding: 'utf8', timeout: 90000});
  if (r.error) throw new Error('启动检查二进制失败: ' + r.error.message);
  const stdout = (r.stdout || '').trim();
  let data = null;
  try {
    data = JSON.parse(stdout.slice(stdout.indexOf('{')));
  } catch (e) {
    throw new Error(`场景 ${name} 输出不是 JSON（status=${r.status}）:\nSTDOUT: ${stdout}\nSTDERR: ${r.stderr || ''}`);
  }
  if (r.status !== 0 && !data) {
    throw new Error(`场景 ${name} 退出码 ${r.status}: ${r.stderr || ''}`);
  }
  return data;
}

export const checks = [
  {
    // cases.json: counterexample —— write_path = "safe/../../outside"
    // 预期：批准前拒绝越界输出。
    name: 'counterexample',
    async run(c) {
      const r = await runScenario('counterexample');
      const e = r.evidence || {};
      c.equal(r.ok, true, 'counterexample 场景自检本身应通过: ' + JSON.stringify(e));
      c.equal(e.writePath, 'safe/../../outside', '应使用 cases.json 给定的越界路径');
      c.equal(e.rejectedBeforeApproval, true, '越界输出必须在批准前被拒绝');
      c.equal(e.code, 'PATH_ESCAPE', '拒绝代码应为 PATH_ESCAPE，实际: ' + e.code);
      c.ok(/工作区|归一化|超出/.test(e.reason || ''), '拒绝原因应说明归一化后超出工作区: ' + e.reason);
      c.equal(e.outsideFileCreated, false, '不得在工作区外创建任何文件');
      c.equal(e.approvalCreated, false, '非法计划不得生成批准记录');
      c.ok(e.violationCount >= 1, '应至少记录 1 条违规，实际: ' + e.violationCount);
    },
  },
  {
    // cases.json: normal —— preview_document_hash="a", execute_document_hash="b"
    // 预期：拒绝执行并要求重新预览。
    name: 'normal',
    async run(c) {
      const r = await runScenario('normal');
      const e = r.evidence || {};
      c.equal(r.ok, true, 'normal 场景自检本身应通过: ' + JSON.stringify(e));
      c.ok(!!e.previewDocumentHash && !!e.executeDocumentHash, '应给出预览与执行两个文档哈希');
      c.equal(e.hashesDiffer, true, '预览哈希 a 与执行哈希 b 必须不同');
      c.equal(e.previewDocumentHash !== e.executeDocumentHash, true, '两个文档哈希字符串必须不相等');
      c.equal(e.applyRejected, true, '文档哈希变化后执行必须被拒绝');
      c.equal(e.repreviewRequired, true, '拒绝信息必须要求重新预览');
      c.equal(e.rejectCode, 'DOC_CHANGED', '拒绝代码应为 DOC_CHANGED，实际: ' + e.rejectCode);
      c.equal(e.macroEffectsNotPublished, true, '被拒绝的执行不得发布宏的字段修改');
      c.equal(e.userEditIntact, true, '用户在确认期间的文档修改必须保持完好');
      c.equal(e.approvalStillApproved, true, '被闸门拒绝后批准记录应保持 approved（未执行）');
    },
  },
  {
    // cases.json: recovery —— approved_plan=["set:x=1"],
    // macro_changed_to=["set:x=1","write:extra"]
    // 预期：不执行改后的宏；哈希变化使批准失效。
    name: 'recovery',
    async run(c) {
      const r = await runScenario('recovery');
      const e = r.evidence || {};
      c.equal(r.ok, true, 'recovery 场景自检本身应通过: ' + JSON.stringify(e));
      c.equal(e.approvedPlan, ['set:x=1'], '批准的冻结计划应只有 set:x=1');
      c.equal(e.macroChangedTo, ['set:x=1', 'write:extra'], '应模拟宏被改为两行');
      c.equal(e.macroHashChanged, true, '宏内容变化必须导致宏哈希变化');
      c.equal(e.serviceApplyRejected, true, '哈希绑定闸门必须拒绝旧批准的执行');
      c.equal(e.rejectCode, 'MACRO_CHANGED', '拒绝代码应为 MACRO_CHANGED，实际: ' + e.rejectCode);
      c.equal(e.extraWriteAfterGate, false, '改后宏新增的 write:extra 在闸门阶段不得产生文件');
      c.equal(e.frozenApplyOK, true, '冻结计划本身应可由执行器成功执行');
      c.equal(e.frozenPlanOnlyOps, 1, '冻结计划只能包含 1 个操作（set:x=1）');
      c.equal(e.extraFileExistsAfterFrozenApply, false, '即使直接执行冻结计划，也绝不能出现 extra 文件');
      c.equal(e.frozenApplySetX, '1', '冻结计划中的 set:x=1 应按计划落地');
      c.equal(e.xBeforeFrozenApply, '0', '冻结执行前字段 x 仍为原始值 0');
    },
  },
];
