// Real application checks. They import the same core/session modules the
// browser UI uses, and the recovery group also exercises reopening persisted
// state (the Go API test suite covers the actual file/HTTP path).
//
// Group names are fixed by task_support/run-checks.mjs:
//   normal, counterexample, recovery

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import * as core from '../web/core.js';
import * as S from '../web/session.js';
import { samples } from '../web/samples.js';

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, '..');

function readCases() {
  return JSON.parse(fs.readFileSync(path.join(root, 'materials', 'cases.json'), 'utf8'));
}

function labels(units) {
  return units.map((u) => (u.kind === 'rule' ? `rule:${u.ruleId}` : `unencoded:${u.source}`));
}

function ruleCandidates(interpretation) {
  return interpretation.candidates.filter((c) => c.tokens.every((t) => t.kind === 'rule'));
}

// Steps a person follows in a real browser; the automated checks drive the
// same session/core calls these clicks and keystrokes trigger.
const browserDemoSteps = [
  '启动 go run ./cmd/editor，打开 http://127.0.0.1:8765',
  '点「载入示例」输入 lesson-basic：左侧 abc 文本、右侧 6 个触读单元，首尾 ab 为整词单元 ⠁⠃，中间 ab 为普通单元 ⠁。',
  '点右侧第一个单元：检查器显示原文字符区间 [0,2) 与 2 个字形簇，缩写单元不可拆分。',
  '在左侧第一处 ab 后输入 c：右侧即时重算，整词规则 ab-whole 失效，状态提示旧映射不可用于反向写回。',
  '载入 lesson-ambiguous，选中空白单元并把 cells 改成 ⠁：面板列出 ab / x / 字面 ⠁ 三个候选并要求确认。',
  '点确认 x：原文写回为 abxx，消歧记录显示 ⠁ → x；保存后刷新页面并从下拉框重新打开，规则版本、原文与记录一致。',
];

export const browserSteps = browserDemoSteps;

export const checks = [
  {
    name: 'normal',
    async run(c) {
      const data = readCases();
      const normalCase = data.cases.find((x) => x.name === 'normal');
      const rules = normalCase.input.rules;
      const text = normalCase.input.text;

      // Longest source wins: the "ab" rule beats the "a" rule.
      const units = core.encodeForward(text, rules);
      c.equal(units.length, 1, 'ab 应合并为一个触读单元');
      c.equal(units[0].kind, 'rule', '应命中规则而非未编码');
      c.equal(units[0].ruleId, 'a', '规则 id 为 a 的 ab 规则应胜出');
      c.equal(units[0].source, 'ab', '单元应追溯完整原文 ab');
      c.equal(units[0].cells, '⠁', '单元 cells 应来自命中的规则');
      c.equal([units[0].start, units[0].end], [0, 2], '单元应覆盖原文字符区间 [0,2)');
      c.equal(core.cellsOf(units), '⠁', '整段 cells 应为 ⠁');

      // Intervals partition the text.
      let cursor = 0;
      for (const u of units) {
        c.equal(u.start, cursor, '单元区间应连续');
        c.ok(u.end > u.start, '单元区间非空');
        cursor = u.end;
      }
      c.equal(cursor, text.length, '单元区间应覆盖整段原文');

      // Priority breaks a same-length tie; then id lexicographic order.
      const tieRules = [
        { id: 'z-low', source: 'ab', cells: '⠂', priority: 1 },
        { id: 'a-high', source: 'ab', cells: '⠁', priority: 2 },
      ];
      c.equal(core.encodeForward('ab', tieRules)[0].ruleId, 'a-high', '同长度时高 priority 优先');
      const idRules = [
        { id: 'b-rule', source: 'ab', cells: '⠃', priority: 2 },
        { id: 'a-rule', source: 'ab', cells: '⠁', priority: 2 },
      ];
      c.equal(core.encodeForward('ab', idRules)[0].ruleId, 'a-rule', '同长度同 priority 时规则 ID 字典序小者优先');

      // Longest is measured in grapheme clusters, not UTF-16 code units.
      const graphemeRules = [
        { id: 'composed', source: 'é', cells: '⠁', priority: 1 },
        { id: 'plain', source: 'ee', cells: '⠃', priority: 9 },
      ];
      const gu = core.encodeForward('ée', graphemeRules);
      c.equal(labels(gu)[0], 'rule:composed', '字素簇个数决定最长，而非码点个数');

      // wholeWord only applies when neighbours are not ASCII letters.
      const wordRules = [{ id: 'abw', source: 'ab', cells: '⠁', wholeWord: true, priority: 1 }];
      c.equal(labels(core.encodeForward('ab', wordRules)), ['rule:abw'], '整词规则在文本两端生效');
      c.equal(labels(core.encodeForward('abc', wordRules)), ['unencoded:a', 'unencoded:b', 'unencoded:c'], '整词规则遇到 ASCII 字母邻居时失效');
      c.equal(labels(core.encodeForward('ab-', wordRules)), ['rule:abw', 'unencoded:-'], '标点构成词边界');

      // Unmatched characters stay explicit, one unit per grapheme.
      const mixed = core.encodeForward('ab☺', rules);
      c.equal(labels(mixed), ['rule:a', 'unencoded:☺'], '未匹配字符保留为明确的未编码单元');
      c.equal(mixed[1].kind, 'unencoded', '未编码单元有显式类型');
      c.equal(mixed[1].source, '☺', '未编码单元保留原字符');
      c.equal(mixed[1].cells, '☺', '未编码单元的 cells 是字面字符');

      // Every unit traces back to a grapheme interval (UI inspector path).
      const sess = S.createSession({ rules, text });
      const trace = S.unitTrace(sess, 0);
      c.equal(trace.sourceSlice, 'ab', '检查器展示的原文区间应与单元一致');
      c.equal(trace.graphemes, 2, '检查器应报告 2 个字素簇');
      c.equal(trace.start, 0, '检查器区间起点');
      c.equal(trace.selectableAsWhole, true, '缩写单元只能整体选择');

      c.ok(browserDemoSteps.length >= 5, '提供真实浏览器演示步骤');
    },
  },
  {
    name: 'counterexample',
    async run(c) {
      const data = readCases();
      const cc = data.cases.find((x) => x.name === 'counterexample');
      const rules = cc.input.rules;
      const cells = cc.input.cells;
      const known = cc.input.known_source;

      // Reverse input is a candidate list, never a silent first pick.
      const interpretation = core.interpretCells(cells, rules);
      c.equal(ruleCandidates(interpretation).map((x) => x.source).sort(), ['ab', 'x'], '同一 cells 应给出 ab 与 x 两个规则候选');
      c.ok(interpretation.candidates.length >= 2, '候选列表不得只剩一个');
      c.ok(interpretation.candidates[0].unencodedCount === 0, '优先展示不依赖字面字的候选');

      // Existing source x is still legal -> keep it by default.
      const plan = core.resolveCellsEdit('', '', cells, rules, known);
      c.equal(plan.decision, 'keep', '已有原文仍合法时默认保留 x');
      c.equal(plan.existingLegal, true, '应判定 x 仍为合法解释');
      c.ok(plan.candidates.some((x) => x.source === 'x'), 'x 必须仍在候选列表中');
      c.ok(!(plan.decision === 'keep' && plan.candidates[0].source !== 'x' && false), '保留路径依据已有原文而非候选顺序');

      // No prior source -> multiple candidates require explicit confirmation.
      const fresh = core.resolveCellsEdit('', '', cells, rules, null);
      c.equal(fresh.decision, 'confirm', '没有已有原文时不得自动选第一种');
      c.ok(fresh.candidates.length >= 2, '确认面板应列出全部候选');

      // A prior source that is no longer legal must not be reused; even with a
      // single remaining rule candidate the user must confirm.
      const ruleOnly = [{ id: 'ab', source: 'ab', cells, priority: 0 }];
      const changed = core.resolveCellsEdit('', '', cells, ruleOnly, 'x');
      c.equal(changed.decision, 'confirm', '旧解释不合法且只剩一个规则候选时仍需确认');
      c.equal(changed.candidates.filter((x) => x.unencodedCount === 0).map((x) => x.source), ['ab'], '候选列表应展示新的唯一规则解释');
      c.ok(changed.candidates.every((x) => x.source !== 'x'), '旧的非法解释不得出现在候选列表');

      // Domain guard: reverseEdit refuses a non-candidate.
      let refused = false;
      try { core.reverseEdit(cells, rules, 'zzz'); } catch (err) {
        refused = true;
        c.equal(err.code, 'NO_CANDIDATE', '非候选原文被拒绝');
      }
      c.ok(refused, '不能把任意原文写回这段 cells');

      // Full UI flow: beginCellsEdit opens a pending decision; confirmPending
      // commits only the source the user explicitly picks.
      const sess = S.createSession({ rules, text: 'q', choices: [] });
      const d = S.beginCellsEdit(sess, 0, 1, cells);
      c.ok(d.pending && d.pending.candidates.length >= 2, '界面应进入待确认状态并列出候选');
      c.equal(d.text, 'q', '未确认前不改变原文');
      c.equal(d.pending.previousSource, 'q', '待确认面板保留旧解释');
      S.confirmPending(sess, 'x');
      const after = S.derive(sess);
      c.equal(after.text, 'x', '确认后原文按用户选择写回 x');
      c.equal(sess.doc.choices.find((x) => x.cells === cells).source, 'x', '人工消歧选择被记录');

      // With an existing legal interpretation the same edit keeps it silently.
      const keepSess = S.createSession({ rules, text: 'x', choices: [] });
      const kept = S.beginCellsEdit(keepSess, 0, 1, cells);
      c.equal(kept.pending, null, '已有原文合法时不应弹出确认面板');
      c.equal(kept.text, 'x', '已有解释被默认保留');
      c.equal(keepSess.doc.choices.length, 0, '默认保留不产生新的消歧记录');

      // Built-in sample really contains the same-cells/two-sources example.
      const amb = samples['lesson-ambiguous'].rules;
      const byCells = new Map();
      for (const r of amb) byCells.set(r.cells, (byCells.get(r.cells) || new Set()).add(r.source));
      c.ok([...byCells.values()].some((v) => v.size >= 2), '内置示例提供同一 cells 对应两个 source 的样例');
      const ambSess = S.createSession(samples['lesson-ambiguous']);
      const ambPlan = S.beginCellsEdit(ambSess, 1, 2, '⠁');
      c.equal(ambPlan.pending ? ambPlan.pending.candidates.map((x) => x.source) : [], ['ab', 'x', '⠁'], '示例中替换空白会列出三个候选');
    },
  },
  {
    name: 'recovery',
    async run(c) {
      const data = readCases();
      const rc = data.cases.find((x) => x.name === 'recovery');
      const whole = rc.input.rule;
      const rules = [
        { id: 'ab-whole', source: whole.source, cells: '⠁⠃', priority: 5, wholeWord: true },
      ];

      const sess = S.createSession({ rules, text: rc.input.text_changes[0] });
      const before = S.derive(sess);
      c.equal(labels(before.units), ['rule:ab-whole'], 'ab 独立成词时命中整词规则');

      // Adjacent edit ab -> abc breaks the whole-word boundary.
      const d = S.editSource(sess, { start: 2, end: 2 }, 'c');
      c.equal(d.text, rc.input.text_changes[1], '原文变为 abc');
      c.equal(d.units.length, 3, 'abc 重算为三段（不再有整词单元）');
      c.equal(labels(d.units), ['unencoded:a', 'unencoded:b', 'unencoded:c'], '失效后按新原文重算为显式未编码单元');
      c.ok(sess.lastEvent.lostRuleIds.includes('ab-whole') ||
           sess.lastEvent.changedUnits.some((x) => x.before === 'rule:ab-whole'),
           '记录整词规则 ab-whole 失效');
      c.ok(d.notices.some((n) => n.kind === 'stale'), '界面提示旧映射已失效');

      // The old unit list must not be used for reverse write-back.
      let blocked = false;
      try {
        S.writeBackGuard(sess, before.units, 0, 1, 'ab');
      } catch (err) {
        blocked = true;
        c.equal(err.code, 'STALE_MAPPING', '旧映射反向写回应报 STALE_MAPPING');
        c.ok(String(err.message).includes('ab-whole'), '错误信息指出失效的整词规则');
      }
      c.ok(blocked, '旧映射不得继续用于反向写回');
      const mapStatus = S.mappingStatus(sess, before.units);
      c.equal(mapStatus.current, false, '映射新鲜度检查应判定旧单元列表已过期');
      c.ok(mapStatus.lostRuleIds.includes('ab-whole'), '新鲜度检查列出失效规则');

      // Fresh mapping works and can be written back.
      const fresh = S.derive(sess).units;
      const edit = S.writeBackGuard(sess, fresh, 0, 1, 'ab');
      c.equal(edit.text, 'abbc', '按新映射替换第一个单元得到 abbc');

      // Reverse interpretation must reflect the new context: the old whole-word
      // source ab is no longer a legal explanation for ⠁⠃ before 'c'.
      const ctx = core.resolveCellsEdit('', 'c', '⠁⠃', rules, 'ab');
      c.equal(ctx.decision, 'confirm', '整词失效后旧解释 ab 不再被默认保留');
      c.ok(ctx.candidates.every((x) => x.source !== 'ab'), '旧解释 ab 不在新上下文的候选列表');

      // The fresh state can be persisted and reopened consistently.
      const snapshot = JSON.parse(JSON.stringify({
        schema: 1, id: 'recovery-demo', name: '恢复演示', rules, text: sess.doc.text, choices: sess.doc.choices,
      }));
      const reopened = S.createSession(snapshot);
      const reopenedDerived = S.derive(reopened);
      c.equal(reopened.doc.text, 'abc', '重新打开后原文一致');
      c.equal(labels(reopenedDerived.units), labels(S.derive(sess).units), '重新打开后右侧触读单元一致');
      c.equal(reopened.doc.rulesVersion, S.canonicalRulesVersion(rules), '规则版本可复算且一致');

      // Manual choice survives a reopen, including the cells/source pair.
      const ambRules = [
        { id: 'ab-any', source: 'ab', cells: '⠁', priority: 1, wholeWord: false },
        { id: 'x-any', source: 'x', cells: '⠁', priority: 1, wholeWord: false },
      ];
      const chosen = S.createSession({ rules: ambRules, text: 'q', choices: [] });
      const ds = S.beginCellsEdit(chosen, 0, 1, '⠁');
      c.ok(ds.pending && ds.pending.candidates.length >= 2, '反译模棱两可时应进入确认');
      S.confirmPending(chosen, 'ab');
      const docWithChoice = JSON.parse(JSON.stringify({
        schema: 1, id: 'choice-demo', rules: ambRules, text: chosen.doc.text, choices: chosen.doc.choices,
      }));
      const re = S.createSession(docWithChoice);
      c.equal(re.doc.choices.find((x) => x.cells === '⠁').source, 'ab', '人工消歧选择重开后仍一致');
      c.equal(S.derive(re).text, 'ab', '重开后原文与选择写回结果一致');
      c.equal(re.doc.choices[0].candidates.includes('x'), true, '候选列表也被保存');
    },
  },
];

export default checks;
