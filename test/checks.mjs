// test/checks.mjs — 任务规定的真实实现检查。
//
// 三组检查（normal / counterexample / recovery）直接调用 Go 实现：
// 先 `go build` 出本地二进制，再通过 `rule-review analyze` 子进程
// （与 HTTP /api/review 共用 internal/analyze 内核）提交 materials/cases.json
// 中的真实用例并断言结果。这样检查不依赖 TCP 端口，也不使用任何采样。
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import vm from 'node:vm';
import {spawnSync} from 'node:child_process';
import {fileURLToPath} from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const materials = JSON.parse(fs.readFileSync(path.join(root, 'materials', 'cases.json'), 'utf8'));
const casesByName = Object.fromEntries(materials.cases.map((c) => [c.name, c]));

// 直接加载页面使用的 web/enumcheck.js（浏览器独立小域枚举器），在 Node VM
// 中执行其纯逻辑，核对它与 Go 区域分析/暴力枚举三方一致。
const enumSandbox = {};
vm.runInNewContext(fs.readFileSync(path.join(root, 'web', 'enumcheck.js'), 'utf8'), enumSandbox, {filename: 'web/enumcheck.js'});
const RREnumCheck = enumSandbox.RREnumCheck;
if (!RREnumCheck || typeof RREnumCheck.compareWithReport !== 'function') {
  throw new Error('web/enumcheck.js 未导出 RREnumCheck');
}

// 复用任务缓存目录里已预热的 Go 构建缓存；不可写时回退到系统临时目录。
function resolveGoEnv() {
  const env = {...process.env, GOTOOLCHAIN: 'local', GOPROXY: 'off', GOTELEMETRY: 'off'};
  if (!env.GOCACHE) {
    const candidates = [
      path.join(root, '..', 'cache', 'go-build'),
      path.join(os.tmpdir(), 'rule-review-go-build-cache')
    ];
    for (const dir of candidates) {
      try {
        fs.mkdirSync(dir, {recursive: true});
        fs.accessSync(dir, fs.constants.W_OK);
        env.GOCACHE = dir;
        break;
      } catch { /* try next */ }
    }
  }
  return env;
}
const goEnv = resolveGoEnv();

function resolveGo() {
  const candidates = ['go', '/opt/homebrew/bin/go', '/usr/local/go/bin/go', '/usr/local/bin/go'];
  for (const cmd of candidates) {
    const probe = spawnSync(cmd, ['version'], {env: goEnv, encoding: 'utf8', timeout: 15000});
    if (probe.status === 0) return cmd;
  }
  throw new Error('未找到 Go 工具链（需要 Go 1.22+）；请确认 go 在 PATH 中');
}
const goBin = resolveGo();

const serverBin = path.join(os.tmpdir(), `rule-review-check-${process.pid}-${Date.now()}`);
const build = spawnSync(goBin, ['build', '-o', serverBin, '.'], {
  cwd: root,
  env: goEnv,
  encoding: 'utf8',
  timeout: 150000,
  maxBuffer: 16 * 1024 * 1024
});
if (build.status !== 0) {
  throw new Error('Go 实现构建失败:\n' + (build.stdout || '') + '\n' + (build.stderr || ''));
}
process.on('exit', () => { try { fs.rmSync(serverBin, {force: true}); } catch { /* ignore */ } });

// 调用真实 Go 分析内核（CLI 信封与 POST /api/review 完全一致）。
function analyze(payload) {
  const r = spawnSync(serverBin, ['analyze'], {
    input: JSON.stringify(payload),
    encoding: 'utf8',
    timeout: 60000,
    maxBuffer: 32 * 1024 * 1024
  });
  if (r.error) throw r.error;
  if (r.status !== 0) {
    throw new Error(`Go analyze 退出码 ${r.status}\nstdout: ${r.stdout || ''}\nstderr: ${r.stderr || ''}`);
  }
  try {
    return JSON.parse(r.stdout);
  } catch (e) {
    throw new Error('Go analyze 输出不是 JSON: ' + e.message + '\n' + (r.stdout || '').slice(0, 2000) + '\n' + (r.stderr || ''));
  }
}

// materials/cases.json 的简化域格式 -> 应用规范 Table（裸数组条件由 Go 解析）。
function caseToTable(c) {
  const fields = Object.entries(c.input.domain || {}).map(([id, bounds]) => ({
    id, kind: 'integer', min: bounds[0], max: bounds[1]
  }));
  const rows = (c.input.rows || []).map((r, i) => {
    const conditions = {};
    for (const [k, v] of Object.entries(r)) {
      if (k !== 'action') conditions[k] = v;
    }
    return {id: `${c.name}-row-${i + 1}`, action: r.action, conditions};
  });
  return {fields, rows};
}

function expectCrossCheckAgrees(c, report, label) {
  c.ok(report.crossCheck && report.crossCheck.eligible === true, `${label}: 小域应执行独立枚举核对`);
  c.equal(report.crossCheck.consistent, true, `${label}: Go 独立暴力枚举必须与区域分析一致`);
  c.equal(report.crossCheck.enumerated, Number(report.summary.totalConfigs), `${label}: 枚举配置数必须等于完整域大小`);
}

// 浏览器端 enumcheck.js 的第三套独立标量枚举必须与 Go 报告一致。
function expectJsEnumAgrees(c, table, report, label) {
  const cmp = RREnumCheck.compareWithReport(table, report);
  c.ok(cmp.ok === true, `${label}: 浏览器 JS 独立枚举必须与 Go 区域分析一致\n${cmp.lines.join('\n')}`);
}

function expectJsPartialAgrees(c, table, partialValues, pr, label) {
  const cmp = RREnumCheck.compareWithPartial(table, partialValues, pr);
  c.ok(cmp.ok === true, `${label}: 浏览器 JS partial 枚举必须与 Go 一致\n${cmp.lines.join('\n')}`);
}

export const checks = [
  {
    name: 'normal',
    async run(c) {
      const tc = casesByName.normal;
      c.ok(!!tc, 'materials/cases.json 包含 normal 用例');
      const table = caseToTable(tc);
      const report = analyze({table});

      c.equal(report.ok, true, 'normal: Go 分析成功');
      c.equal(report.summary.gapRegions, 0, 'normal: 完整覆盖，缺口区域数为 0');
      c.equal(report.summary.conflictRegions, 0, 'normal: 无冲突区域');
      c.equal(report.minGap, null, 'normal: 不存在最小缺口见证');
      c.equal(report.minConflict, null, 'normal: 不存在最小冲突见证');
      c.equal(report.summary.atomicRegions, 2, 'normal: [0,4] 与 [5,9] 相邻边界只切出 2 个原子段，不因边界假缺口');
      c.equal(report.summary.totalConfigs, '10', 'normal: 域 x∈[0,9] 共 10 个完整配置');
      expectCrossCheckAgrees(c, report, 'normal');
      c.equal(report.crossCheck.enumerated, 10, 'normal: 独立枚举恰好核对 10 个配置');
      expectJsEnumAgrees(c, table, report, 'normal');
    }
  },
  {
    name: 'counterexample',
    async run(c) {
      const tc = casesByName.counterexample;
      c.ok(!!tc, 'materials/cases.json 包含 counterexample 用例');
      const table = caseToTable(tc);
      const report = analyze({table});

      c.equal(report.summary.gapRegions, 0, 'counterexample: 两段并集覆盖全域，无缺口');
      c.equal(report.summary.conflictRegions, 1, 'counterexample: 仅重叠段 [5,6] 为一个冲突区域');
      c.ok(report.minConflict !== null, 'counterexample: 给出最小冲突见证');
      c.equal(report.minConflict.values, [5], 'counterexample: 最小冲突完整配置为 x=5（按字段序）');
      c.equal(report.minConflict.config.x, 5, 'counterexample: 见证 config.x=5');
      c.equal(report.minConflict.actions, ['HIGH', 'LOW'], 'counterexample: 冲突动作为 ASCII 排序的 HIGH/LOW');
      c.equal(report.minConflict.rowIndexes, [0, 1], 'counterexample: 见证实际命中第 0、1 行');
      c.equal(report.minConflict.rows.length, 2, 'counterexample: 点见证可看到 2 条实际命中行');
      c.equal(report.minConflict.rows.map((r) => r.action), ['LOW', 'HIGH'], 'counterexample: 命中行按表序为 LOW 然后 HIGH');
      c.equal(report.minConflict.rows[0].conditions.x, [0, 6], 'counterexample: 首行条件 [0,6] 随见证返回');
      expectCrossCheckAgrees(c, report, 'counterexample');
      c.ok(report.crossCheck.checks.some((line) => line.includes('最小冲突见证一致')), 'counterexample: 枚举核对明细包含最小冲突一致结论');
      expectJsEnumAgrees(c, table, report, 'counterexample');
    }
  },
  {
    name: 'recovery',
    async run(c) {
      const tc = casesByName.recovery;
      c.ok(!!tc, 'materials/cases.json 包含 recovery 用例');
      const table = caseToTable(tc);

      // 全表结论：最小缺口 x=4。
      const full = analyze({table});
      c.ok(full.minGap !== null, 'recovery: 全表分析给出最小缺口见证');
      c.equal(full.minGap.values, [4], 'recovery: 最小缺口完整配置为 x=4');
      c.equal(full.minGap.rowIndexes, [], 'recovery: 缺口见证没有任何行命中');
      c.equal(full.summary.gapConfigs, '1', 'recovery: 缺口恰为单个配置 x=4');
      c.equal(full.summary.conflictRegions, 0, 'recovery: 不相交区间无冲突');
      expectCrossCheckAgrees(c, full, 'recovery-full');
      expectJsEnumAgrees(c, table, full, 'recovery-full');

      // 部分输入 {}：所有字段未知 —— 不得当成空串或 0 默认值。
      const partial = tc.input.partial && typeof tc.input.partial === 'object' ? tc.input.partial : {};
      const report = analyze({table, partial});
      const pr = report.partial;
      c.ok(pr !== null && pr !== undefined, 'recovery: 返回部分输入分析');
      c.equal(pr.knownFields.length, 0, 'recovery: partial {} 没有已知字段');
      c.equal(pr.unknownFields, ['x'], 'recovery: x 明确为未知字段');
      c.equal(pr.gapPossible, true, 'recovery: 部分输入下可能落空');
      c.equal(pr.conflictPossible, false, 'recovery: 部分输入下不可能冲突');
      c.ok(pr.gapWitness !== null, 'recovery: 给出可展开的缺口完整见证');
      c.equal(pr.gapWitness.values, [4], 'recovery: partial 最小缺口见证 x=4');
      c.equal(pr.gapWitness.rows.length, 0, 'recovery: 缺口见证展开后无命中行');
      c.equal(pr.possibleActions, ['HIGH', 'LOW'], 'recovery: 所有可能动作并集按 ASCII 排序为 HIGH、LOW');
      c.ok(pr.crossCheck && pr.crossCheck.eligible === true, 'recovery: partial 独立枚举执行');
      c.equal(pr.crossCheck.consistent, true, 'recovery: partial 枚举与区域分析一致');
      expectJsPartialAgrees(c, table, {}, pr, 'recovery-partial-empty');

      // 填入已知值 x=2 后只剩 LOW 行可能命中，且不落空。
      const narrowed = analyze({table, partial: {x: 2}});
      const np = narrowed.partial;
      c.equal(np.possibleActions, ['LOW'], 'recovery-x2: 已知 x=2 时只有 LOW 可能');
      c.equal(np.gapPossible, false, 'recovery-x2: x=2 被 [0,3] 覆盖，不会落空');
      c.equal(np.conflictPossible, false, 'recovery-x2: x=2 不会冲突');
      c.equal(np.crossCheck.consistent, true, 'recovery-x2: 枚举核对一致');
      expectJsPartialAgrees(c, table, {x: 2}, np, 'recovery-x2');

      // 越域 / 类型错误必须作为输入错误返回（CLI 退出码 1）。
      const bad = spawnSync(serverBin, ['analyze'], {
        input: JSON.stringify({table, partial: {x: 10}}),
        encoding: 'utf8', timeout: 30000
      });
      c.ok(bad.status !== 0, 'recovery-bad-input: x=10 越域必须被拒绝');
      const badBody = JSON.parse(bad.stdout || '{}');
      c.equal(badBody.error, 'invalid_table_or_partial', 'recovery-bad-input: 返回结构化错误码');
    }
  }
];
