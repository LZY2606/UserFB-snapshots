// test/checks.mjs —— 官方检查入口 task_support/run-checks.mjs 会导入本文件。
// 三组检查分别对应 materials/cases.json 的 normal / counterexample /
// recovery：每组都把真实的 Go 实现（cmd/patchreview 编译出的同一核心）
// 作为子进程调用，覆盖 LCS 映射定位、歧义候选与“确认前不写盘”、
// 重叠整批拒绝与逐字节不变，以及应用/撤销的字节一致性。
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import crypto from 'node:crypto';
import {fileURLToPath} from 'node:url';
import {spawnSync} from 'node:child_process';

const REPO_ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const MATERIALS = JSON.parse(fs.readFileSync(path.join(REPO_ROOT, 'materials', 'cases.json'), 'utf8'));
const CASE = Object.fromEntries(MATERIALS.cases.map((c) => [c.name, c]));

const sha256 = (buf) => crypto.createHash('sha256').update(buf).digest('hex');
const tmpRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'patchreview-checks-'));

let binaryPromise = null;

function findGo() {
  if (process.env.GO_BIN && fs.existsSync(process.env.GO_BIN)) return process.env.GO_BIN;
  const candidates = ['go', '/opt/homebrew/bin/go', '/usr/local/go/bin/go', '/usr/local/bin/go'];
  for (const g of candidates) {
    const r = spawnSync(g, ['version'], {encoding: 'utf8'});
    if (r.status === 0) return g;
  }
  throw new Error('未找到 Go 工具链（需要 go 命令来构建真实实现）');
}

// 构建 cmd/patchreview（纯标准库），三组检查共享同一个二进制。
function ensureBinary() {
  if (binaryPromise) return binaryPromise;
  binaryPromise = (async () => {
    const go = findGo();
    const binDir = path.join(os.tmpdir(), 'patchreview-check-bin');
    fs.mkdirSync(binDir, {recursive: true});
    const bin = path.join(binDir, process.platform === 'win32' ? 'patchreview.exe' : 'patchreview');
    const build = spawnSync(go, ['build', '-o', bin, './cmd/patchreview'], {
      cwd: REPO_ROOT,
      encoding: 'utf8',
      timeout: 170000,
      env: {...process.env, CGO_ENABLED: '0'},
    });
    if (build.status !== 0 || !fs.existsSync(bin)) {
      throw new Error('Go 构建失败:\n' + (build.stderr || '') + (build.stdout || ''));
    }
    return bin;
  })();
  return binaryPromise;
}

async function cli(args) {
  const bin = await ensureBinary();
  const r = spawnSync(bin, args, {encoding: 'utf8', timeout: 60000, maxBuffer: 32 * 1024 * 1024});
  let json = null;
  const out = (r.stdout || '').trim();
  if (out) {
    try { json = JSON.parse(out); } catch { /* 保留原文用于报错 */ }
  }
  return {status: r.status, stdout: r.stdout || '', stderr: r.stderr || '', json};
}

function newDir(prefix) {
  return fs.mkdtempSync(path.join(tmpRoot, prefix + '-'));
}

// 把行内容数组按 LF + 末尾换行写成文件（材料输入的标准形态）。
function writeLineFile(file, lines) {
  fs.writeFileSync(file, lines.join('\n') + '\n');
}

function writeSession(dir, {baseLines, workLines, hunks, baseBytes, workBytes}) {
  fs.mkdirSync(dir, {recursive: true});
  const base = path.join(dir, 'base.conf');
  const work = path.join(dir, 'work.conf');
  const patchPath = path.join(dir, 'patch.json');
  if (baseBytes !== undefined) fs.writeFileSync(base, baseBytes);
  else writeLineFile(base, baseLines);
  if (workBytes !== undefined) fs.writeFileSync(work, workBytes);
  else writeLineFile(work, workLines);
  fs.writeFileSync(patchPath, JSON.stringify({format: 'line-patch/1', hunks}, null, 2));
  const stateDir = path.join(dir, 'state');
  return {base, work, patch: patchPath, stateDir};
}

function copyExample(name, dir) {
  const src = path.join(REPO_ROOT, 'examples', name);
  fs.mkdirSync(dir, {recursive: true});
  for (const f of fs.readdirSync(src)) {
    fs.copyFileSync(path.join(src, f), path.join(dir, f));
  }
  return {
    base: path.join(dir, 'base.conf'),
    work: path.join(dir, 'work.conf'),
    patch: path.join(dir, 'patch.json'),
    stateDir: path.join(dir, 'state'),
  };
}

async function analyze(paths, extraArgs = []) {
  return cli(['analyze', '--base', paths.base, '--work', paths.work, '--patch', paths.patch, '--state-dir', paths.stateDir, ...extraArgs]);
}
async function apply(paths, extraArgs = []) {
  return cli(['apply', '--base', paths.base, '--work', paths.work, '--patch', paths.patch, '--state-dir', paths.stateDir, ...extraArgs]);
}
async function undo(work, stateDir) {
  return cli(['undo', '--work', work, '--state-dir', stateDir]);
}

/* ============================ normal ============================ */

const normal = {
  name: 'normal',
  async run(c) {
    const input = CASE.normal.input;
    // 材料 normal：base=[head,x,tail]，work 顶部插入 new，hunk=[2,"x","y"]。
    const dir = newDir('normal');
    const paths = writeSession(dir, {
      baseLines: input.base,
      workLines: input.work,
      hunks: [input.hunk],
    });
    const originalWork = fs.readFileSync(paths.work);

    const a = await analyze(paths);
    c.equal(a.status, 0, 'normal: analyze 应成功退出');
    c.ok(a.json && Array.isArray(a.json.hunkPlans), 'normal: 输出包含 hunkPlans');
    const hp = a.json.hunkPlans[0];
    c.equal(hp.status, 'resolved', 'normal: 唯一映射应直接解析');
    c.equal(hp.target, {start: 3, end: 3}, 'normal: 利用 LCS 偏移定位到工作副本第 3 行，而不是基线行号 2');
    c.ok(hp.alignment.some((p) => p.base === 2 && p.work === 3), 'normal: 映射必须包含 基线第2行(x) -> 工作第3行');
    c.ok(!hp.alignment.some((p) => p.base === 2 && p.work === 2), 'normal: 不得把基线第2行映射到工作第2行(head)');
    c.equal(a.json.preview[2].text, 'y', 'normal: 预览第 3 行是新行 y');
    c.equal(a.json.preview.map((l) => l.text).join('|'), 'new|head|y|tail', 'normal: 预览全文正确');

    const r = await apply(paths);
    c.equal(r.status, 0, 'normal: apply 成功退出');
    c.equal(r.json.ok, true, 'normal: 回执 ok=true');
    c.equal(r.json.finalIntervals[0], {start: 3, end: 3}, 'normal: 回执最终位置与预览行号一致(第3行)');
    const afterApply = fs.readFileSync(paths.work);
    c.equal(afterApply.toString('utf8'), 'new\nhead\ny\ntail\n', 'normal: 磁盘内容等于预览结果');
    c.equal(sha256(afterApply), r.json.afterSha256, 'normal: 磁盘 sha256 与回执一致');

    const u = await undo(paths.work, paths.stateDir);
    c.equal(u.status, 0, 'normal: undo 成功退出');
    c.equal(u.json.ok, true, 'normal: 撤销回执 ok=true');
    c.ok(fs.readFileSync(paths.work).equals(originalWork), 'normal: 撤销后工作副本逐字节恢复');
    c.equal(sha256(fs.readFileSync(paths.work)), sha256(originalWork), 'normal: 撤销后 sha256 与初始一致');

    //  shipped 混合行尾示例：未改动行的 CRLF/LF 与末尾无换行必须原样保留。
    const eolDir = newDir('eol');
    const eolPaths = copyExample('mixed-eol', eolDir);
    const eolOriginal = fs.readFileSync(eolPaths.work);
    const ea = await analyze(eolPaths);
    c.equal(ea.json.hunkPlans[0].target, {start: 4, end: 4}, 'mixed-eol: 补丁定位到工作第 4 行');
    const previewLine4 = ea.json.preview.find((l) => l.n === 4);
    c.equal(previewLine4.text, 'key_b: 20', 'mixed-eol: 预览第4行替换为 key_b: 20');
    c.equal(previewLine4.eol, '\n', 'mixed-eol: 新行继承被替换行的 LF');
    c.equal(ea.json.preview.find((l) => l.n === 6).eol, '', 'mixed-eol: 末行仍无换行');
    const er = await apply(eolPaths);
    c.equal(er.json.ok, true, 'mixed-eol: 应用成功');
    const expectedEol = Buffer.from(
      '# 混合行尾示例：工作副本（CRLF 开头）\r\n' +
      '# 前置插入的无关行（LF）\n' +
      'key_a: 1\r\n' +
      'key_b: 20\n' +
      'key_c: 3\r\n' +
      'key_d: 4',
      'utf8',
    );
    c.ok(fs.readFileSync(eolPaths.work).equals(expectedEol), 'mixed-eol: 输出字节中其余 CRLF/LF 与 EOF 无换行全部保持');
    const eu = await undo(eolPaths.work, eolPaths.stateDir);
    c.equal(eu.json.ok, true, 'mixed-eol: 撤销成功');
    c.ok(fs.readFileSync(eolPaths.work).equals(eolOriginal), 'mixed-eol: 撤销逐字节还原混合行尾文件');
  },
};

/* ========================== counterexample ========================== */

const counterexample = {
  name: 'counterexample',
  async run(c) {
    const input = CASE.counterexample.input; // {work:["x","a","x"], candidates:[1,3]}
    const dir = newDir('counter');
    // 最小一致会话：基线只有一行 x（旧分支中该说明仅一段），工作副本有两段。
    const paths = writeSession(dir, {
      baseLines: ['x'],
      workLines: input.work,
      hunks: [[1, 'x', 'z']],
    });
    const before = fs.readFileSync(paths.work);

    const a = await analyze(paths);
    c.equal(a.status, 0, 'counterexample: analyze 退出 0');
    const hp = a.json.hunkPlans[0];
    c.equal(hp.status, 'ambiguous', 'counterexample: 两个最优映射给出不同区间 -> 歧义');
    c.equal(hp.candidates.map((x) => x.start), input.candidates, 'counterexample: 候选起始行恰为材料 candidates [1,3]');
    c.equal(hp.candidates.map((x) => x.end), [1, 3], 'counterexample: 候选区间为 [1,1] 与 [3,3]');
    c.equal(a.json.resolvable, false, 'counterexample: 未选择时计划不可应用');
    c.ok(fs.readFileSync(paths.work).equals(before), 'counterexample: 展示歧义阶段不写盘');

    // 未选择位置直接 apply：必须拒绝且文件不变。
    const rejected = await apply(paths);
    c.equal(rejected.status, 3, 'counterexample: 歧义未选时 apply 退出码 3');
    c.equal(rejected.json.ok, false, 'counterexample: 回执 ok=false');
    c.equal(rejected.json.code, 'ambiguous', 'counterexample: 拒绝码 ambiguous');
    c.ok(fs.readFileSync(paths.work).equals(before), 'counterexample: 确认前不写盘，文件字节不变');

    // 用户选择第 3 行（第二个 x）：按选择落位。
    const choose3 = await apply(paths, ['--choose', '0=3']);
    c.equal(choose3.status, 0, 'counterexample: 选择候选3后 apply 成功');
    c.equal(choose3.json.ok, true, 'counterexample: 选择后回执 ok');
    c.equal(fs.readFileSync(paths.work).toString('utf8'), 'x\na\nz\n', 'counterexample: 选中第3行被替换，第1行 x 保持');
    c.equal(choose3.json.finalIntervals[0], {start: 3, end: 3}, 'counterexample: 最终位置=用户选择的第3行');
    const u1 = await undo(paths.work, paths.stateDir);
    c.equal(u1.json.ok, true, 'counterexample: 撤销成功');
    c.ok(fs.readFileSync(paths.work).equals(before), 'counterexample: 撤销回到歧义场景初始字节');

    // 另起一会话选择第 1 行，证明不会静默取第一个、选择双向生效。
    const dir2 = newDir('counter-choose1');
    const paths2 = writeSession(dir2, {baseLines: ['x'], workLines: input.work, hunks: [[1, 'x', 'z']]});
    const choose1 = await apply(paths2, ['--choose', '0=1']);
    c.equal(choose1.json.ok, true, 'counterexample: 选择候选1可应用');
    c.equal(fs.readFileSync(paths2.work).toString('utf8'), 'z\na\nx\n', 'counterexample: 选择第1行时替换第一个 x，第二个保持');

    // 随仓库提供的“重复段落”示例：真实文件上应得到两个候选 [2,3] 与 [6,7]。
    const ex = await analyze({
      base: path.join(REPO_ROOT, 'examples', 'duplicate-paragraph', 'base.conf'),
      work: path.join(REPO_ROOT, 'examples', 'duplicate-paragraph', 'work.conf'),
      patch: path.join(REPO_ROOT, 'examples', 'duplicate-paragraph', 'patch.json'),
      stateDir: path.join(tmpRoot, 'dup-readonly-state'),
    });
    const dhp = ex.json.hunkPlans[0];
    c.equal(dhp.status, 'ambiguous', 'duplicate-paragraph 示例: 报告歧义');
    c.equal(dhp.candidates.map((x) => [x.start, x.end]), [[2, 3], [6, 7]], 'duplicate-paragraph 示例: 两段完全相同说明对应两个候选区间');

    // 示例副本上不选择直接写入必须被拒绝且字节不变。
    const dupDir = newDir('dup-apply');
    const dupPaths = copyExample('duplicate-paragraph', dupDir);
    const dupBefore = fs.readFileSync(dupPaths.work);
    const dupReject = await apply(dupPaths);
    c.equal(dupReject.json.code, 'ambiguous', 'duplicate-paragraph 示例: 未选位置拒绝写入');
    c.ok(fs.readFileSync(dupPaths.work).equals(dupBefore), 'duplicate-paragraph 示例: 拒绝后文件逐字节不变');
  },
};

/* ============================ recovery ============================ */

const recovery = {
  name: 'recovery',
  async run(c) {
    const selectedIntervals = CASE.recovery.input.selected_intervals; // [[2,4],[4,5]]
    const dir = newDir('overlap');
    const lines = ['L1', 'L2', 'L3', 'L4', 'L5', 'L6'];
    const paths = writeSession(dir, {
      baseLines: lines,
      workLines: lines,
      hunks: [
        [[2, 4], ['L2', 'L3', 'L4'], ['N2', 'N3', 'N4']],
        [[4, 5], ['L4', 'L5'], ['N4', 'N5']],
      ],
    });
    const before = fs.readFileSync(paths.work);

    const a = await analyze(paths);
    c.equal(a.status, 0, 'recovery: analyze 成功');
    const plan = a.json;
    c.equal(plan.hunkPlans[0].target, {start: 2, end: 4}, 'recovery: 块1 初始区间 [2,4]');
    c.equal(plan.hunkPlans[1].target, {start: 4, end: 5}, 'recovery: 块2 初始区间 [4,5]');
    c.equal(plan.overlaps.length, 1, 'recovery: 检出一组重叠');
    c.equal(plan.overlaps[0].intervals, selectedIntervals, 'recovery: 重叠区间与材料 selected_intervals 完全一致');
    c.equal(plan.resolvable, false, 'recovery: 重叠时计划不可应用');
    c.ok(plan.preview === undefined, 'recovery: 重叠时不生成预览');

    const r = await apply(paths);
    c.equal(r.status, 4, 'recovery: 重叠 apply 退出码 4');
    c.equal(r.json.ok, false, 'recovery: 整批回执 ok=false');
    c.equal(r.json.code, 'overlap', 'recovery: 拒绝码 overlap');
    c.ok(fs.readFileSync(paths.work).equals(before), 'recovery: 整体拒绝后文件逐字节不变');
    c.ok(!fs.existsSync(path.join(paths.stateDir, 'manifest.json')), 'recovery: 拒绝发生在备份/写盘之前，不留备份清单');

    // 相邻块（首尾相接，如 [2,3] 与 [4,5]）必须允许，并在同一初始副本上求区间。
    const adjDir = newDir('adjacent');
    const adjLines = ['A1', 'A2', 'A3', 'A4', 'A5', 'A6'];
    const adjPaths = writeSession(adjDir, {
      baseLines: adjLines,
      workLines: adjLines,
      hunks: [
        [[2, 3], ['A2', 'A3'], ['B2', 'B3']],
        [[4, 5], ['A4', 'A5'], ['B4', 'B5']],
      ],
    });
    const adjBefore = fs.readFileSync(adjPaths.work);
    const aa = await analyze(adjPaths);
    const adjPlan = aa.json;
    c.equal(adjPlan.resolvable, true, 'adjacent: 相邻（不共享行）区间不判重叠');
    c.equal(adjPlan.overlaps.length, 0, 'adjacent: 无重叠记录');
    c.equal(adjPlan.hunkPlans[0].finalInterval, {start: 2, end: 3}, 'adjacent: 块1 最终位置 [2,3]');
    c.equal(adjPlan.hunkPlans[1].finalInterval, {start: 4, end: 5}, 'adjacent: 块2 最终位置 [4,5]');
    const ar = await apply(adjPaths);
    c.equal(ar.json.ok, true, 'adjacent: 相邻批量应用成功');
    c.equal(fs.readFileSync(adjPaths.work).toString('utf8'), 'A1\nB2\nB3\nB4\nB5\nA6\n', 'adjacent: 两个相邻块按预期合并写入');
    const au = await undo(adjPaths.work, adjPaths.stateDir);
    c.equal(au.json.ok, true, 'adjacent: 撤销成功');
    c.ok(fs.readFileSync(adjPaths.work).equals(adjBefore), 'adjacent: 撤销逐字节恢复');

    // 随仓库提供的 overlap-reject 示例：真实补丁同样整体拒绝、文件不变。
    const ovDir = newDir('overlap-example');
    const ovPaths = copyExample('overlap-reject', ovDir);
    const ovBefore = fs.readFileSync(ovPaths.work);
    const oa = await analyze(ovPaths);
    c.equal(oa.json.overlaps[0].intervals, [[3, 5], [5, 6]], 'overlap-reject 示例: 检出共享第5行的区间');
    const or = await apply(ovPaths);
    c.equal(or.json.code, 'overlap', 'overlap-reject 示例: apply 返回 overlap');
    c.ok(fs.readFileSync(ovPaths.work).equals(ovBefore), 'overlap-reject 示例: 拒绝后文件逐字节不变');
  },
};

export const checks = [normal, counterexample, recovery];
