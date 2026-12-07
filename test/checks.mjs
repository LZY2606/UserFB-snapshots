// Automated checks required by the task harness. Each group drives the real
// Go construction engine through its CLI entry point — the same packages the
// HTTP handlers use — so no parser generator and no mocked implementation is
// involved. The sandbox used by the harness forbids listening ports, so the
// browser-driven part of the workflow is documented in README.md as explicit
// demo steps; these checks cover the underlying behavior end to end.
import {spawnSync} from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

const repo = process.cwd();
const bin = path.join(os.tmpdir(), `lralr-check-${process.pid}`);

function buildBinary() {
  const r = spawnSync('go', ['build', '-o', bin, './cmd/lralr'], {
    cwd: repo, encoding: 'utf8', env: {...process.env, GOTELEMETRY: 'off'},
  });
  if (r.status !== 0) throw new Error('go build failed: ' + (r.stderr || r.stdout));
}

function cli(args, body) {
  const r = spawnSync(bin, args, {
    cwd: repo, encoding: 'utf8', maxBuffer: 64 * 1024 * 1024,
    input: body === undefined ? undefined : JSON.stringify(body),
    env: {...process.env, GOTELEMETRY: 'off'},
  });
  if (r.status !== 0) throw new Error(`lralr ${args.join(' ')} failed: ${r.stderr}`);
  return JSON.parse(r.stdout);
}

const mergeGrammar = {
  terminals: ['a', 'b', 'c', 'd', 'e'],
  nonterminals: ['S', 'A', 'B'],
  start: 'S',
  rules: [
    {id: 's1', lhs: 'S', rhs: ['a', 'A', 'd']},
    {id: 's2', lhs: 'S', rhs: ['b', 'A', 'e']},
    {id: 's3', lhs: 'S', rhs: ['a', 'B', 'e']},
    {id: 's4', lhs: 'S', rhs: ['b', 'B', 'd']},
    {id: 'a1', lhs: 'A', rhs: ['c']},
    {id: 'b1', lhs: 'B', rhs: ['c']},
  ],
};

const ambiguousGrammar = {
  terminals: ['+', 'id'],
  nonterminals: ['E'],
  start: 'E',
  rules: [
    {id: 'e1', lhs: 'E', rhs: ['E', '+', 'E']},
    {id: 'e2', lhs: 'E', rhs: ['id']},
  ],
};

const epsilonGrammar = {
  terminals: ['a'],
  nonterminals: ['S', 'A'],
  start: 'S',
  rules: [
    {id: 'r1', lhs: 'S', rhs: ['A']},
    {id: 'r2', lhs: 'A', rhs: ['a', 'A']},
    {id: 'r3', lhs: 'A', rhs: []},
  ],
};

buildBinary();

export const checks = [
  {
    name: 'normal',
    async run(c) {
      const an = cli(['analyze'], mergeGrammar);
      // The supplied grammar must be conflict-free for canonical LR(1)...
      c.equal(an.canonical.conflicts.length, 0, '规范 LR(1) 表无冲突');
      c.equal(an.canonical.states.length, 14, '规范 LR(1) 生成 14 个状态');
      // ...but LR(0)-core merging introduces exactly two reduce/reduce pairs.
      c.equal(an.lalr.states.length, 13, 'LALR 合并后为 13 个状态');
      c.equal(an.lalr.counts.mergeReduceReduce, 2, '合并新引入两个归约/归约冲突');
      c.equal(an.lalr.counts.canonicalShiftReduce, 0, '不存在被误标的移进/归约冲突');
      for (const cf of an.lalr.conflicts) {
        c.equal(cf.scope, 'merge', '冲突必须标为合并新引入而非文法固有');
        c.equal(cf.sharedStates.length, 0, '合并冲突的两个候选贡献状态互不相交');
      }
      // Lookaheads trace back to the concrete original LR(1) states and rules.
      const merged = an.lalr.states.find((s) => s.canonicalIds.length === 2);
      c.ok(merged, '存在由两个 LR(1) 状态合并而成的 LALR 状态');
      const origins = merged.items.flatMap((it) => it.origins);
      for (const la of ['d', 'e']) {
        const hit = origins.filter((o) => o.terminal === la);
        c.ok(hit.length >= 1 && hit.every((o) => o.states.length >= 1),
          `前瞻 ${la} 能回到原 LR(1) 状态与产生式来源`);
      }

      // Without an explicit choice the replay stops at the conflicting cell.
      const stopped = cli(['parse'], {grammar: mergeGrammar, tokens: ['a', 'c', 'd'], table: 'lalr'});
      c.equal(stopped.trace.status, 'conflict', 'LALR 解析必须停在冲突格');
      c.equal(stopped.trace.conflict.candidates.length, 2, '冲突格保留两个候选而不是偷选第一个');
      c.equal(stopped.trace.steps.at(-1).kind, 'conflict', '最后一步为 conflict 而非任何动作');

      // The same grammar parses cleanly on the canonical table.
      const clean = cli(['parse'], {grammar: mergeGrammar, tokens: ['a', 'c', 'd'], table: 'lr1'});
      c.equal(clean.trace.status, 'accepted', '规范 LR(1) 表上同一输入可接受');

      // Resume the LALR run using only item-set identity (no state numbers).
      const identity = stopped.trace.conflict.stateIdentity;
      const resumed = cli(['parse'], {
        grammar: mergeGrammar, tokens: ['a', 'c', 'd'], table: 'lalr',
        resolutions: [{stateIdentity: identity, lookahead: 'd', kind: 'reduce', ruleId: 'a1'}],
      });
      c.equal(resumed.trace.status, 'accepted', '按项目集身份给出选择后解析继续并接受');
      c.ok(resumed.trace.steps.some((s) => s.resolutionApplied), '回放标记了显式选择的步骤');

      // After editing the grammar (an extra unreachable production leaves all
      // reachable item-set identities intact), the same identity-keyed choice
      // must be recovered without any state number involved.
      const edited = structuredClone(mergeGrammar);
      edited.terminals.push('z');
      edited.nonterminals.push('Z');
      edited.rules.push({id: 'z1', lhs: 'Z', rhs: ['z']});
      const editedAnalysis = cli(['analyze'], edited);
      c.equal(editedAnalysis.canonical.states.length, an.canonical.states.length,
        '不可达产生式不改变可达项目集身份');
      const editedRun = cli(['parse'], {
        grammar: edited, tokens: ['a', 'c', 'd'], table: 'lalr',
        resolutions: [{stateIdentity: identity, lookahead: 'd', kind: 'reduce', ruleId: 'a1'}],
      });
      c.equal(editedRun.trace.status, 'accepted', '文法编辑后同身份选择自动恢复并继续解析');

      // An identity coming from a different grammar must never bind to a
      // state merely because some number coincides.
      const foreign = cli(['parse'], {
        grammar: mergeGrammar, tokens: ['a', 'c', 'd'], table: 'lalr',
        resolutions: [{stateIdentity: 'r3:0', lookahead: 'd', kind: 'reduce', ruleId: 'a1'}],
      });
      c.equal(foreign.trace.status, 'conflict', '外来项目集身份不会误绑到新状态');

      // Front-end assets exist and contain the identity-based resolution path.
      const js = fs.readFileSync(path.join(repo, 'internal/web/assets/app.js'), 'utf8');
      c.ok(js.includes('stateIdentity') && js.includes('reconcileResolutions'),
        '前端按项目集身份保存/恢复选择，不依赖旧状态编号');
    },
  },

  {
    name: 'counterexample',
    async run(c) {
      const an = cli(['analyze'], ambiguousGrammar);
      c.equal(an.canonical.conflicts.length, 1, '固有歧义文法在规范表里就有一个冲突');
      const cf = an.canonical.conflicts[0];
      c.equal(cf.type, 'shift-reduce', '冲突类型为移进/归约');
      c.equal(cf.scope, 'canonical', '文法本身的歧义必须标为原有冲突');
      c.ok(cf.sharedStates.length > 0, '两个候选在同一个 LR(1) 状态内共存');
      // Merging must not relabel an existing ambiguity as merge-introduced.
      c.equal(an.lalr.conflicts[0].scope, 'canonical',
        '合并后原有冲突仍标 canonical，不能记成合并新引入');
      // The shift/reduce cell is reached while an E+E prefix is on the stack
      // and another "+" is the lookahead, i.e. id + id + id.
      const stopped = cli(['parse'], {
        grammar: ambiguousGrammar, tokens: ['id', '+', 'id', '+', 'id'], table: 'lr1',
      });
      c.equal(stopped.trace.status, 'conflict', '有冲突时解析停在具体格等待查看候选');
      c.equal(stopped.trace.conflict.candidates.length, 2, '移进与归约两个候选都可见');
    },
  },

  {
    name: 'recovery',
    async run(c) {
      const an = cli(['analyze'], epsilonGrammar);
      c.ok(an.symbols.nullable.includes('A') && an.symbols.nullable.includes('S'),
        '直接与间接 nullable 都收敛到正确集合');
      c.equal(an.canonical.conflicts.length, 0, 'ε 文法规范表无冲突');
      // Rebuilding must produce identical content identities: no duplicated
      // item sets and no dependence on numbering.
      const again = cli(['analyze'], epsilonGrammar);
      c.equal(again.canonical.states.length, an.canonical.states.length,
        '重复构表状态数一致，不会无限生成同一项目集');
      c.equal(again.canonical.states.map((s) => s.sig).join('|'),
        an.canonical.states.map((s) => s.sig).join('|'),
        '项目集身份在重复构表间稳定');

      // Empty input: epsilon closure drives the reductions to acceptance.
      const trace = cli(['parse'], {grammar: epsilonGrammar, tokens: [], table: 'lr1'});
      c.equal(trace.trace.status, 'accepted', '空输入经 ε 归约后接受');
      c.equal(trace.trace.steps.map((s) => s.kind),
        ['reduce', 'reduce', 'accept'], '回放顺序为 ε 归约、S 归约、接受');

      // Left-recursive grammar construction terminates and stops on its
      // genuine ambiguity instead of looping.
      const left = cli(['analyze'], ambiguousGrammar);
      c.ok(left.canonical.states.length < left.limit, '左递归构表正常终止');
    },
  },
];
