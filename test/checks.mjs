// 判定表规则审阅 — 自动化检查。
//
// 三个分组 normal / counterexample / recovery 均通过编译后的真实 Go 程序
// (cmd/racli) 执行分析，并用本文件内独立实现的 JavaScript 小域暴力枚举器
// 逐配置交叉核对，不依赖被检查引擎的任何代码。
//
// 真实浏览器演示步骤见 docs/browser-demo.md（本沙箱禁止本地端口绑定，
// 无法在此会话内启动浏览器，步骤按应用真实控件与接口编写）。
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {spawnSync} from 'node:child_process';

const repoRoot = process.cwd();

/* ---------- 真实 Go 实现的进程入口 ---------- */

const binDir = fs.mkdtempSync(path.join(os.tmpdir(), 'racli-'));
const binPath = path.join(binDir, process.platform === 'win32' ? 'racli.exe' : 'racli');

function buildCli() {
  const r = spawnSync('go', ['build', '-o', binPath, './cmd/racli'], {
    cwd: repoRoot,
    encoding: 'utf8',
    env: {...process.env, GOTELEMETRY: 'off'},
  });
  if (r.status !== 0) {
    throw new Error('go build racli failed:\n' + r.stdout + r.stderr);
  }
}

function runCli(cmd, file, extra = []) {
  const r = spawnSync(binPath, [cmd, '-f', file, ...extra], {
    cwd: repoRoot,
    encoding: 'utf8',
  });
  if (r.status !== 0) {
    throw new Error(`racli ${cmd} failed: ${r.stderr}`);
  }
  return JSON.parse(r.stdout);
}

function writeFixture(name, input) {
  const p = path.join(binDir, name);
  fs.writeFileSync(p, JSON.stringify(input));
  return p;
}

/* ---------- 独立 JavaScript 暴力枚举器（与 Go 引擎无共享代码） ---------- */

// 直接按域枚举每一个完整配置，再逐条规则做朴素判定。
function bruteForce(input) {
  const fieldIds = Object.keys(input.domain).sort(); // ASCII 字段顺序
  const domains = fieldIds.map((id) => {
    const [lo, hi] = input.domain[id];
    const vals = [];
    for (let v = lo; v <= hi; v++) vals.push(v);
    return vals;
  });
  const total = domains.reduce((a, d) => a * d.length, 1);
  if (total > 200000) throw new Error('brute force bound exceeded');

  const rowHits = (cfg, row) => fieldIds.every((id, i) => {
    const cond = row[id];
    if (cond === undefined) return true; // 省略条件 = 全域
    return cfg[i] >= cond[0] && cfg[i] <= cond[1];
  });

  const results = [];
  const cur = fieldIds.map(() => 0);
  for (let n = 0; n < total; n++) {
    // 把线性序号展开为字典序坐标
    let k = n;
    for (let i = fieldIds.length - 1; i >= 0; i--) {
      cur[i] = k % domains[i].length;
      k = Math.floor(k / domains[i].length);
    }
    const cfg = fieldIds.map((id, i) => domains[i][cur[i]]);
    const hitRows = [];
    const actions = new Set();
    input.rows.forEach((row, idx) => {
      if (rowHits(cfg, row)) {
        hitRows.push(`r${idx + 1}`);
        actions.add(row.action);
      }
    });
    results.push({
      config: Object.fromEntries(fieldIds.map((id, i) => [id, cfg[i]])),
      rowIds: hitRows,
      actions: [...actions].sort(),
      gap: hitRows.length === 0,
      conflict: actions.size > 1,
    });
  }
  return {fieldIds, results};
}

// 用 racli match 对暴力枚举的每个完整配置做逐配置核对。
function crossCheckEveryConfig(c, file, brute) {
  let mismatches = 0;
  for (const item of brute.results) {
    const args = Object.entries(item.config).map(([k, v]) => `-c=${k}=${v}`);
    const got = runCli('match', file, args);
    const a = [...got.rowIds].sort();
    const b = [...item.rowIds].sort();
    if (JSON.stringify(a) !== JSON.stringify(b)) mismatches++;
  }
  c.equal(mismatches, 0, '每个完整配置的命中行必须与独立暴力枚举一致');
}

/* ---------- 从随包材料构造三个检查场景 ---------- */

const casesDoc = JSON.parse(fs.readFileSync(path.join(repoRoot, 'materials/cases.json'), 'utf8'));
const byName = Object.fromEntries(casesDoc.cases.map((x) => [x.name, x]));
buildCli();

export const checks = [
  {
    name: 'normal',
    async run(c) {
      const input = byName.normal.input;
      const file = writeFixture('normal.json', input);
      const brute = bruteForce(input);

      // 相邻闭区间 [0,4]/[5,9] 不应在边界 4/5 产生假缺口。
      const res = runCli('analyze', file);
      c.equal(res.exhaustive, true, '分析必须是穷尽的而非采样');
      c.equal(res.gaps.length, 0, '相邻边界表无覆盖漏洞');
      c.equal(res.conflicts.length, 0, '不同动作但不重叠时无冲突');

      // 边界配置的真实命中行。
      const at4 = runCli('match', file, ['-c=x=4']);
      const at5 = runCli('match', file, ['-c=x=5']);
      c.equal(at4.rowIds, ['r1'], '边界 x=4 命中 LOW 行');
      c.equal(at5.rowIds, ['r2'], '边界 x=5 命中 HIGH 行');

      // 独立暴力枚举逐配置核对。
      const gaps = brute.results.filter((r) => r.gap);
      const conflicts = brute.results.filter((r) => r.conflict);
      c.equal(gaps.length, 0, '暴力枚举确认无落空配置');
      c.equal(conflicts.length, 0, '暴力枚举确认无冲突配置');
      crossCheckEveryConfig(c, file, brute);

      // 随包发布表：引擎结论与独立暴力枚举器的见证互相印证。
      const tableFile = path.join(repoRoot, 'materials/table.json');
      const pub = runCli('analyze', tableFile);
      const brutePub = runCli('enumerate', tableFile);
      c.ok(pub.gaps.length >= 1 && pub.conflicts.length >= 1, '发布表同时存在漏洞与冲突区域');
      const gapKey = JSON.stringify(pub.gaps[0].witness.config);
      const conflictKey = JSON.stringify(pub.conflicts[0].witness.config);
      c.ok(
        brutePub.gaps.some((g) => JSON.stringify(g.witness.config) === gapKey),
        '引擎最小漏洞见证必须出现在暴力枚举的落空配置中',
      );
      c.ok(
        brutePub.conflicts.some((g) => JSON.stringify(g.witness.config) === conflictKey),
        '引擎最小冲突见证必须出现在暴力枚举的冲突配置中',
      );
      c.equal(
        brutePub.checked,
        (1000 - 0 + 1) * 2,
        '暴力枚举器核对完整笛卡尔积（小到可枚举时）',
      );
    },
  },

  {
    name: 'counterexample',
    async run(c) {
      const input = byName.counterexample.input;
      const file = writeFixture('counterexample.json', input);
      const brute = bruteForce(input);

      const res = runCli('analyze', file);
      c.equal(res.gaps.length, 0, '重叠表无覆盖漏洞');
      c.equal(res.conflicts.length, 1, '恰好一个冲突区域');
      c.equal(res.conflicts[0].witness.config.x, 5, '最小冲突见证是重叠下界 x=5');
      c.equal(
        [...res.conflicts[0].actions].sort(),
        ['HIGH', 'LOW'],
        '冲突见证同时给出两种矛盾动作',
      );

      // 点见证：实际命中的行。
      const hit = runCli('match', file, ['-c=x=5']);
      c.equal([...hit.rowIds].sort(), ['r1', 'r2'], 'x=5 实际命中两行');
      const before = runCli('match', file, ['-c=x=4']);
      c.equal(before.rowIds, ['r1'], '重叠区外 x=4 只命中 LOW 行');

      // 暴力枚举独立确认冲突从 x=5 开始、到 x=6 结束。
      const conflicts = brute.results.filter((r) => r.conflict);
      c.equal(conflicts.length, 2, '暴力枚举出 2 个冲突配置 x=5,6');
      c.equal(conflicts[0].config.x, 5, '暴力枚举的最小冲突配置也是 x=5');
      crossCheckEveryConfig(c, file, brute);
    },
  },

  {
    name: 'recovery',
    async run(c) {
      const input = byName.recovery.input;
      const file = writeFixture('recovery.json', input);
      const brute = bruteForce(input);

      const res = runCli('analyze', file);
      c.equal(res.gaps.length, 1, '恰好一个漏洞区域');
      c.equal(res.gaps[0].witness.config.x, 4, '最小漏洞见证 x=4');
      c.equal(res.gaps[0].witness.rowIds, [], '漏洞见证不命中任何行');

      // 部分输入（空 partial：所有字段未知，而非默认值）。
      const partial = runCli('partial', file);
      c.equal(partial.possibleActions, ['HIGH', 'LOW'], '未知字段下两种动作都可能');
      c.equal(partial.gapPossible, true, '存在落空可能');
      c.equal(partial.conflictPossible, false, '该表不可能冲突');
      c.equal(partial.gapWitness.config.x, 4, '落空的最小完整见证 x=4');
      c.equal(partial.actionWitnesses.length, 2, '每个可能动作都给出完整见证');

      // 越域输入必须报错，而不是被当成默认值。
      const bad = spawnSync(binPath, ['partial', '-f', writeFixture('bad.json', {
        ...input,
        partial: {x: [-1, 2]},
      })], {cwd: repoRoot, encoding: 'utf8'});
      c.ok(bad.status !== 0, '越域部分输入必须被拒绝');

      // 非法区间草稿：racli analyze 必须报错且不产出结论。
      const invalid = spawnSync(binPath, ['analyze', '-f', writeFixture('invalid.json', {
        domain: {x: [0, 9]},
        rows: [{x: [8, 2], action: 'LOW'}],
      })], {cwd: repoRoot, encoding: 'utf8'});
      c.ok(invalid.status !== 0 && /lo > hi/.test(invalid.stderr), '非法区间 [8,2] 被拒绝');

      // 暴力枚举独立确认只有 x=4 落空。
      const gaps = brute.results.filter((r) => r.gap);
      c.equal(gaps.map((g) => g.config.x), [4], '暴力枚举确认唯一落空配置 x=4');
      crossCheckEveryConfig(c, file, brute);

      // 小域枚举 + 页面资产完整性（浏览器演示所依赖的随包文件）。
      const examples = JSON.parse(fs.readFileSync(path.join(repoRoot, 'web/examples.json'), 'utf8'));
      const ids = examples.map((e) => e.id);
      for (const want of ['boundary-adjacent', 'duplicate-same-action', 'partial-input', 'small-enum', 'invalid-draft']) {
        c.ok(ids.includes(want), `随包示例包含 ${want}`);
      }
      const small = examples.find((e) => e.id === 'small-enum');
      const smallFile = writeFixture('small.json', small.spec);
      const eng = runCli('analyze', smallFile);
      const bf = runCli('enumerate', smallFile);
      c.equal(bf.checked, 6, '小域枚举 6 个完整配置');
      c.equal(eng.conflicts.length, bf.conflicts.length, '小域冲突区域数与枚举冲突配置数一致（每区域单配置）');
      c.equal(eng.gaps.length, bf.gaps.length, '小域漏洞区域数与枚举漏洞配置数一致');
      // 前端脚本与页面必须存在且语法合法。
      c.ok(fs.existsSync(path.join(repoRoot, 'web/index.html')), '页面 index.html 存在');
      const syntax = spawnSync('node', ['--check', path.join(repoRoot, 'web/app.js')], {encoding: 'utf8'});
      c.equal(syntax.status, 0, 'web/app.js 语法检查通过');
    },
  },
];
