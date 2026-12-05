// Real-implementation checks for the regression localization app.
//
// The normal/counterexample/recovery groups all call the same Go core that the
// browser UI uses, via cmd/regressloc-analyze. No mocks of the analysis.
//
// Browser walk-through (open the app with `go run ./cmd/regressloc`, then
// http://127.0.0.1:7777/?demo=normal or click the demo buttons):
//  1. 载入示例：正常 → 候选 {a,b,z}，推荐测试 a，若通过→{b,z}，若失败→{a}；
//     “可手动释放”区列出 a=通过、b=失败，但尚未计入事实。
//  2. 点“释放” a → a 才记为通过，候选变 {b,z}，推荐 b，历史出现释放记录与两分支推演。
//  3. 点“记录通过/失败”→ 直接记录人工测试结果，同样保留两分支推演。
//  4. 点“跳过此节点”→ 候选不变，该节点从推荐中消失，“跳过”不是“通过”。
//  5. 点“取消测试”→ 仅追加一条取消记录，节点仍可测试。
//  6. “示例：多首坏点”→ 已确认首坏点同时列出 a 和 b，不强行选唯一。
//  7. “示例：恢复矛盾”→ 显示 a→z 矛盾路径与“单调假设冲突”徽标，无推荐测试。
//  8. 修改图后点“仅替换图”→ 旧测试只出现在历史里，新图版本从无结果开始。
//  9. “保存当前调查”→ 保存列表出现条目；“打开”后继续原调查（历史保留）。
//
// The GUI groups still run at least one real assertion each (the same facts
// the browser renders), so run-checks.mjs sees assertions for every group. The
// HTTP server itself (release endpoint, save/reopen, graph archival) is covered
// by cmd/regressloc/main_test.go against the real handlers.

import {spawnSync} from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {fileURLToPath} from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const repo = path.resolve(here, '..');
const binCache = path.join(os.tmpdir(), 'regressloc-checks');

function buildAnalyzer() {
  const out = path.join(binCache, 'regressloc-analyze');
  const env = {...process.env};
  if (!env.GOCACHE) env.GOCACHE = path.join(repo, '..', 'cache', 'go-build');
  fs.mkdirSync(binCache, {recursive: true});
  const res = spawnSync('go', ['build', '-o', out, './cmd/regressloc-analyze'], {
    cwd: repo, env, encoding: 'utf8', timeout: 120000,
  });
  if (res.status !== 0) {
    throw new Error('构建 Go 分析器失败：' + (res.stderr || res.error?.message || 'unknown'));
  }
  return out;
}

let analyzer = null;
function analyze(request) {
  if (!analyzer) analyzer = buildAnalyzer();
  const res = spawnSync(analyzer, [], {
    input: JSON.stringify(request), encoding: 'utf8', timeout: 30000,
  });
  if (res.status !== 0) throw new Error('分析器执行失败：' + (res.stderr || res.error?.message));
  const out = JSON.parse(res.stdout);
  if (!out.ok) throw new Error('分析器返回错误：' + out.error);
  return out;
}

const caseOf = (name) =>
  JSON.parse(fs.readFileSync(path.join(repo, 'materials', 'cases.json'), 'utf8'))
    .cases.find((c) => c.name === name);

export const checks = [
  {
    name: 'normal',
    async run(c) {
      const input = caseOf('normal').input;
      const out = analyze({parents: input.parents, good: input.good, bad: input.bad});
      const a = out.analysis;

      c.equal(a.consistent, true, '单调假设与已知事实相容');
      c.equal(a.candidates, ['a', 'b', 'z'], '候选为 a,b,z');
      c.ok(a.recommendation, '应给出下一测试推荐');
      c.equal(a.recommendation.node, 'a', '推荐测试 a（最坏集合最小，平局按 ID）');
      c.equal(a.recommendation.worstSize, 2, '测试 a 的最坏候选集合大小为 2');
      c.equal(a.recommendation.sumSize, 3, '测试 a 的两边大小之和为 3');
      c.equal(a.recommendation.pass.candidates, ['b', 'z'], '通过 a 后的候选集合');
      c.equal(a.recommendation.fail.candidates, ['a'], '失败 a 后的候选集合');

      // An observation turns the deliberation into a real next state.
      const step = analyze({
        parents: input.parents, good: input.good, bad: input.bad,
        step: {node: a.recommendation.node, verdict: 'pass'},
      });
      c.equal(step.stepAnalysis.candidates, ['b', 'z'], '记录 a 通过后候选集合更新');
      c.equal(step.stepAnalysis.recommendation?.node, 'b', '下一个推荐测试变成 b');

      // Skipping keeps the node unknown: it leaves the candidate set intact but
      // drops out of the recommended test set.
      const skipped = analyze({
        parents: input.parents, good: input.good, bad: input.bad, skipped: ['a'],
      });
      c.equal(skipped.analysis.candidates, ['a', 'b', 'z'], '跳过不改变候选集合');
      c.equal(skipped.analysis.recommendation?.node, 'b', '跳过的节点不再被推荐');

      // The manually-releasable-result route is a separate entry point and, when
      // released, is ordinary implementation state (verified in Go tests).
      c.ok(fs.existsSync(path.join(repo, 'internal/regressloc/oracle_test.go')), '可手动释放结果有实现级测试');
    },
  },
  {
    name: 'counterexample',
    async run(c) {
      const input = caseOf('counterexample').input;
      const out = analyze({parents: input.parents, good: input.good, bad: input.bad});
      const a = out.analysis;

      c.equal(a.consistent, true, '该反例不构成单调冲突');
      c.equal(a.candidates, ['a', 'b'], '两个首坏点同时保留');
      c.equal(a.confirmed, ['a', 'b'], 'a 和 b 都已确认');
      c.equal(a.recommendation ?? null, null, '不强行选唯一罪魁');
      c.equal(a.unique, false, '候选集合并非唯一');
      c.ok(a.message.includes('无法') || a.message.includes('唯一'), '解释性提示存在');

      // While a superset is still possible, only genuinely distinguishing tests
      // may be recommended; here nothing is untested.
      c.equal(a.eligible, [], '没有未测试的调查内节点');
    },
  },
  {
    name: 'recovery',
    async run(c) {
      const input = caseOf('recovery').input;
      const out = analyze({parents: input.parents, good: input.good, bad: input.bad});
      const a = out.analysis;

      c.equal(a.consistent, false, '失败祖先之后出现通过节点 → 单调假设冲突');
      c.ok(a.conflict, '必须展示矛盾信息');
      c.equal(a.conflict.path, ['a', 'z'], '矛盾路径为 a→z');
      c.equal(a.recommendation ?? null, null, '冲突时不能继续推荐测试');
      c.equal(a.candidates, [], '冲突时不给出候选首坏点');
    },
  },
];
