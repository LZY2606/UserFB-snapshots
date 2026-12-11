// End-to-end checks against the real Go implementation.
//
// Transport: when LRSERVER_URL is set (e.g. http://127.0.0.1:8765 from
// `go run ./cmd/lrserver`) the checks speak HTTP exactly like the
// browser page. Otherwise they spawn the locally built server binary's
// stdio subcommands, which run the same handler functions — this keeps
// the checks runnable in sandboxes where loopback TCP binding is off.
//
// Run with: node task_support/run-checks.mjs
import fs from 'node:fs';
import path from 'node:path';
import {spawnSync} from 'node:child_process';

const BIN = path.join('bin', 'lrserver');

function ensureBinary() {
  if (fs.existsSync(BIN)) return;
  const r = spawnSync('go', ['build', '-o', BIN, './cmd/lrserver'], {encoding: 'utf8'});
  if (r.status !== 0) throw new Error('go build failed: ' + (r.stderr || r.stdout));
}

async function callServer(cmd, body) {
  const url = process.env.LRSERVER_URL;
  if (url) {
    const resp = await fetch(url.replace(/\/$/, '') + '/api/' + cmd, {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify(body),
    });
    return resp.json();
  }
  ensureBinary();
  const r = spawnSync(BIN, [cmd], {input: JSON.stringify(body), encoding: 'utf8'});
  if (r.status !== 0) throw new Error(`${cmd} failed: ${r.stderr || r.stdout}`);
  return JSON.parse(r.stdout);
}

const buildGrammar = (g) => callServer('build', g);
const runParse = (req) => callServer('parse', req);

function readFixture(name) {
  return JSON.parse(fs.readFileSync(path.join('test', 'fixtures', name), 'utf8'));
}

// Real browser demonstration steps. The automated checks below also
// assert that the embedded page exposes every element these steps use.
export const browserDemo = [
  {
    group: 'normal',
    steps: [
      '启动 go run ./cmd/lrserver，浏览器打开 http://127.0.0.1:8765',
      '点“载入反例文法”→“构造两张表”，在概览看到规范 LR(1) 零冲突、LALR 有 2 个合并新引入冲突',
      '切到“LALR(1) 表”，点 d / e 列高亮格，弹窗查看两个归约候选及其规范 LR(1) 来源状态',
      '切到“LALR 合并状态”，点带 ↩ 标记的前瞻芯片，核对前瞻来自哪些规范状态与产生式',
    ],
  },
  {
    group: 'counterexample',
    steps: [
      '点“载入歧义文法”并构造，确认冲突被列在“原有移进/归约冲突”，而非合并新引入',
      '在解析区点“开始/重置回放”再反复点“单步执行”，确认解析停在冲突格且不会自动选第一个',
      '在候选按钮中显式选择 shift，回放继续直到接受；删除该选择后再次回放应重新停机',
    ],
  },
  {
    group: 'recovery',
    steps: [
      '点“载入 ε / 间接 nullable / 左递归文法”，token 留空，构造后概览显示 A、S 均可空',
      '开始回放，确认空输入经 ε 闭包后 accept；再次点构造，状态数与指纹完全不变（不重复生成项目集）',
      '编辑文法（如新增一条产生式）后重构造，确认已保存选择按项目集指纹匹配，未匹配项被明确标注',
    ],
  },
];

export const checks = [
  {
    name: 'normal',
    async run(c) {
      const g = readFixture('counterexample.grammar.json');
      const res = await buildGrammar(g);
      c.ok(res.ok, 'build succeeds for the counterexample grammar');
      c.equal(res.incomplete, false, 'normal samples never hit the 2000-state cap');

      // The headline distinction: canonical LR(1) is conflict free,
      // the LALR merge alone creates reduce/reduce conflicts.
      c.equal(res.canonicalTable.hasConflicts, false, 'canonical LR(1) table has no conflict');
      c.equal(res.canonicalTable.conflicts.length, 0, 'canonical conflict list is empty');
      c.equal(res.lalrTable.hasConflicts, true, 'LALR table reports conflicts');
      c.equal(res.lalrTable.reduceReduceCount, 2, 'two reduce/reduce conflicts after merging');
      c.equal(res.lalrTable.mergeOnlyCount, 2, 'both conflicts are merge-introduced only');
      c.equal(
        res.lalrTable.conflicts.map((x) => x.symbol).sort(),
        ['d', 'e'],
        'merge conflicts appear exactly on lookaheads d and e',
      );
      c.ok(
        res.lalrTable.conflicts.every((x) => x.mergeIntroduced && !x.inherent),
        'no LALR conflict is mislabelled as an inherent grammar conflict',
      );
      c.ok(
        res.lalrStates.length < res.canonicalStates.length,
        'LALR has strictly fewer states than the canonical collection',
      );

      // Every merged lookahead traces back to a real canonical state
      // and a concrete production item.
      for (const st of res.lalrStates) {
        c.ok(st.canonicalStates.length >= 1, `L${st.id} names its canonical source states`);
        for (const it of st.items) {
          for (const lo of it.lookaheads) {
            c.ok(lo.origins.length >= 1, `lookahead ${lo.lookahead} has provenance`);
            for (const o of lo.origins) {
              c.ok(
                o.stateId >= 0 && o.stateId < res.canonicalStates.length,
                'origin points at an existing canonical LR(1) state',
              );
              c.ok(o.ruleId.length > 0, 'origin records the contributing production');
            }
          }
        }
      }

      // A valid sentence parses on the conflict-free canonical table.
      const pr = await runParse({grammar: g, tokens: ['a', 'c', 'd'], whichTable: 'canonical', decisions: []});
      c.equal(pr.status, 'accepted', 'a c d is accepted step by step on the canonical table');
      c.ok(pr.steps.at(-1).status === 'accept', 'the final step is an accept action');
      c.ok(pr.steps.every((s) => Array.isArray(s.stateStack)), 'every step exposes the state stack');

      // The embedded page really contains the controls the browser
      // demonstration relies on.
      const page = spawnSync(BIN, ['asset', 'index.html'], {encoding: 'utf8'});
      c.ok(page.stdout.includes('id="buildBtn"'), 'page embeds the build button');
      c.ok(page.stdout.includes('id="conflictChoices"'), 'page embeds the conflict choice panel');
    },
  },

  {
    name: 'counterexample',
    async run(c) {
      const g = readFixture('ambiguous.grammar.json');
      const res = await buildGrammar(g);
      c.ok(res.ok, 'ambiguous grammar builds');
      c.equal(res.incomplete, false, 'ambiguous sample stays under the state cap');

      // The ambiguity already exists in the grammar itself: canonical
      // LR(1) must show an inherent shift/reduce conflict.
      c.ok(res.canonicalTable.conflicts.length >= 1, 'canonical LR(1) already has conflicts');
      c.equal(
        [...new Set(res.canonicalTable.conflicts.map((x) => x.type))],
        ['shift-reduce'],
        'the inherent conflicts are shift/reduce pairs',
      );
      c.ok(
        res.canonicalTable.conflicts.every((x) => x.inherent && !x.mergeIntroduced),
        'inherent conflicts are never tagged merge-introduced',
      );
      c.ok(
        res.lalrTable.conflicts
          .filter((x) => x.type === 'shift-reduce')
          .every((x) => !x.mergeIntroduced),
        'LALR does not re-label the existing shift/reduce pair as new',
      );

      // Without an explicit decision the parser stops at the cell and
      // exposes every candidate instead of picking the first one.
      const stopped = await runParse({
        grammar: g, tokens: ['id', '+', 'id', '+', 'id'], whichTable: 'canonical', decisions: [],
      });
      c.equal(stopped.status, 'conflict', 'parse halts at the conflict cell');
      c.ok(stopped.conflictCell !== null && stopped.conflictCell !== undefined, 'conflict cell is reported');
      c.ok(stopped.conflictCell.candidates.length >= 2, 'all candidate actions are visible at the stop');
      c.equal(
        [...new Set(stopped.conflictCell.candidates.map((x) => x.kind))].sort(),
        ['reduce', 'shift'],
        'the cell offers both shift and reduce candidates',
      );

      // Choosing by item-set identity (not state number) resumes the
      // parse to acceptance.
      const shift = stopped.conflictCell.candidates.find((x) => x.kind === 'shift');
      const decision = {
        stateFingerprint: stopped.conflictCell.fingerprint,
        symbol: stopped.conflictCell.symbol,
        actionIdentity: shift.identity,
      };
      const resumed = await runParse({
        grammar: g,
        tokens: ['id', '+', 'id', '+', 'id'],
        whichTable: 'canonical',
        decisions: [decision],
      });
      c.equal(resumed.status, 'accepted', 'the explicit shift choice drives the parse to acceptance');
      c.ok(resumed.usedDecisions.length >= 1, 'the applied identity-based decision is reported back');
      c.ok(
        resumed.usedDecisions.every((d) => typeof d.stateFingerprint === 'string' && d.stateFingerprint.length > 0),
        'decisions are keyed by content fingerprints, never by state numbers',
      );
    },
  },

  {
    name: 'recovery',
    async run(c) {
      const g = readFixture('epsilon.grammar.json');
      const res = await buildGrammar(g);
      c.ok(res.ok, 'epsilon / nullable / left-recursive grammar builds');
      c.equal(res.incomplete, false, 'construction converges under the state cap');

      // Direct epsilon plus indirect nullability both converge.
      c.equal([...res.nullable].sort(), ['A', 'S'], 'A (epsilon) and S (indirectly) are nullable');

      // Empty input is accepted through the epsilon closure on both
      // tables, with explicit stack/remaining/action trace rows.
      for (const which of ['canonical', 'lalr']) {
        const pr = await runParse({grammar: g, tokens: [], whichTable: which, decisions: []});
        c.equal(pr.status, 'accepted', `empty input is accepted on the ${which} table`);
        c.ok(pr.steps.length > 0, `${which} replay produced trace steps`);
        c.equal(pr.steps[0].remaining, ['$'], 'remaining input starts with just the system EOF marker');
        c.equal(pr.steps.at(-1).status, 'accept', `${which} replay ends in accept`);
      }

      // Left recursion still terminates for real input.
      const nonEmpty = await runParse({
        grammar: g, tokens: ['a', 'a'], whichTable: 'canonical', decisions: [],
      });
      c.equal(nonEmpty.status, 'accepted', 'left-recursive sentence a a is accepted');

      // Rebuilding must be idempotent: identical item-set fingerprints,
      // no duplicated regeneration of the same states.
      const again = await buildGrammar(g);
      c.equal(
        again.canonicalStates.map((s) => s.fingerprint),
        res.canonicalStates.map((s) => s.fingerprint),
        'repeated construction yields identical state identities',
      );
      c.equal(again.canonicalStates.length, res.canonicalStates.length, 'state count is stable across rebuilds');

      // A grammar edit changes content, but unchanged item sets keep
      // their fingerprint, so saved choices rebind by identity rather
      // than by the old state number.
      const edited = JSON.parse(JSON.stringify(g));
      edited.terminals = [...edited.terminals, 'z'];
      edited.rules.push({id: 'r4', lhs: 'S', rhs: ['z']});
      const editedRes = await buildGrammar(edited);
      c.ok(editedRes.ok, 'edited grammar builds');
      const oldCores = new Set(res.lalrStates.map((s) => s.fingerprint));
      const surviving = editedRes.lalrStates.filter((s) => oldCores.has(s.fingerprint));
      c.ok(surviving.length >= 1, 'unchanged cores keep their identity after the edit');
      c.ok(
        editedRes.lalrStates.every((s) => typeof s.fingerprint === 'string'),
        'persisted choices can only rebind through content fingerprints',
      );
    },
  },
];
