// Node's built-in test runner is used for the exhaustive edge-case suite.
// `node --test test/parser.test.mjs`
import test from 'node:test';
import assert from 'node:assert/strict';
import {
  parseMessage,
  planRename,
  formatMessage,
  describeParsed,
  applyEdits,
} from '../core/message-syntax.mjs';

function errorsOf(source, locale = 'en') {
  return parseMessage(source, {locale}).errors.map((error) => error.code);
}

test('plain text and simple placeholders', () => {
  const parsed = parseMessage('Hello {name}, you have {count} messages', {locale: 'en'});
  assert.equal(parsed.valid, true);
  assert.deepEqual(parsed.variables, ['count', 'name']);
  assert.deepEqual(
    parsed.references.map((ref) => ref.kind),
    ['argument', 'argument'],
  );
});

test('plural with all documented categories', () => {
  const source = '{n, plural, zero{none} one{one} two{two} few{few} many{many} other{{n}}}';
  const parsed = parseMessage(source, {locale: 'en'});
  assert.equal(parsed.valid, true);
  assert.equal(parsed.ast.children[0].type, 'plural');
  assert.equal(parsed.ast.children[0].branches.length, 6);
});

test('missing other is always an error, regardless of locale', () => {
  for (const locale of ['en', 'zh', 'fr']) {
    assert.deepEqual(errorsOf('{n, plural, one{a}}', locale), ['missing-other']);
  }
});

test('any language may use a different subset of categories besides other', () => {
  const zh = parseMessage('{n, plural, other{共 {n} 条}}', {locale: 'zh'});
  assert.equal(zh.valid, true);
  const en = parseMessage('{n, plural, one{1 item} other{{n} items}}', {locale: 'en'});
  assert.equal(en.valid, true);
});

test('exact selectors and duplicates', () => {
  const parsed = parseMessage('{n, plural, =0{none} =1{one} other{many}}', {locale: 'en'});
  assert.equal(parsed.valid, true);
  assert.deepEqual(errorsOf('{n, plural, =0{a} =0{b} other{c}}'), ['duplicate-selector']);
  assert.deepEqual(errorsOf('{n, plural, one{a} one{b} other{c}}'), ['duplicate-selector']);
});

test('missing other is reported with a full source range', () => {
  const source = '{n, plural, one{a}}';
  const parsed = parseMessage(source, {locale: 'en'});
  const error = parsed.errors[0];
  assert.equal(error.code, 'missing-other');
  assert.equal(error.start, 0);
  assert.equal(error.end, source.length);
  assert.equal(error.line, 1);
  assert.equal(error.column, 1);
});

test('nested plural branches', () => {
  const source = '{n, plural, one{{m, plural, one{x} other{y}}} other{z}}';
  const parsed = parseMessage(source, {locale: 'en'});
  assert.equal(parsed.valid, true);
  assert.deepEqual(parsed.variables, ['m', 'n']);
  assert.equal(parsed.ast.children[0].branches[0].body.children[0].type, 'plural');
});

test('quoted literals hide braces and placeholders', () => {
  const parsed = parseMessage("'{name}' {name} '{a, plural, other{b}}'", {locale: 'en'});
  assert.equal(parsed.valid, true);
  assert.deepEqual(parsed.variables, ['name']);
  assert.equal(parsed.literals.length, 2);
  assert.equal(formatMessage(parsed.source, {name: 'Ann'}), '{name} Ann {a, plural, other{b}}');
});

test('two adjacent single quotes become one quote', () => {
  const parsed = parseMessage("It''s '{name}'", {locale: 'en'});
  assert.equal(parsed.valid, true);
  assert.equal(formatMessage(parsed.source, {name: 'Ann'}), "It's {name}");
  // Sequential pairs outside a literal each collapse to one quote: a''''b -> a''b.
  assert.equal(parseMessage("a''''b").valid, true);
  assert.equal(formatMessage("a''''b"), "a''b");
  assert.equal(formatMessage("a''b"), "a'b");
});

test('unterminated literal is an error and reports its range', () => {
  const parsed = parseMessage("abc 'unclosed {n} {n}");
  assert.deepEqual(parsed.errors.map((e) => e.code), ['unterminated-literal']);
  assert.equal(parsed.errors[0].start, 4);
  assert.equal(parsed.errors[0].end, parsed.source.length);
});

test('invalid shapes are rejected', () => {
  assert.deepEqual(errorsOf('{n'), ['unterminated-placeholder']);
  assert.deepEqual(errorsOf('{} '), ['expected-name']);
  assert.ok(errorsOf('{n, plural, one{a}').includes('unterminated-plural'));
  assert.ok(errorsOf('{n, plural, one a other{b}}').includes('expected-branch'));
  assert.ok(errorsOf('{n, plural, one{a} other{b}').includes('unterminated-plural'));
  assert.deepEqual(errorsOf('{n, select, one{a} other{b}}'), ['unsupported-placeholder']);
  assert.deepEqual(errorsOf('{1n}'), ['expected-name']);
  assert.deepEqual(errorsOf('{n x}'), ['expected-comma-or-brace']);
  assert.deepEqual(errorsOf('{n} }x'), ['unexpected-closing-brace']);
});

test('slash, percent and hash are plain text', () => {
  const parsed = parseMessage('50% off / 50%% #1 {n}', {locale: 'en'});
  assert.equal(parsed.valid, true);
  assert.equal(formatMessage(parsed.source, {n: 3}), '50% off / 50%% #1 3');
});

test('multi-line source reports accurate line and column', () => {
  const source = '{n, plural,\n  one{item}\n}';
  const parsed = parseMessage(source, {locale: 'en'});
  assert.equal(parsed.valid, false);
  const error = parsed.errors.find((item) => item.code === 'missing-other');
  assert.equal(error.line, 1);
  assert.equal(error.column, 1);

  const parsed2 = parseMessage('line one\nline two {n', {locale: 'en'});
  const unterminated = parsed2.errors.find((item) => item.code === 'unterminated-placeholder');
  assert.equal(unterminated.line, 2);
  assert.equal(unterminated.column, 10);
});

test('applyEdits works right-to-left and renames shift correctly', () => {
  const source = '{n}';
  assert.equal(applyEdits(source, [{start: 1, end: 2, text: 'longer'}]), '{longer}');
  const parsed = parseMessage('{a} {a} {a}');
  const plan = planRename(parsed, 'a', 'xyz');
  assert.equal(plan.text, '{xyz} {xyz} {xyz}');
});

test('rename plan rejects merges and no-ops', () => {
  const parsed = parseMessage('{n} {count}');
  assert.deepEqual(planRename(parsed, 'n', 'count'), {
    ok: false,
    reason: 'merge',
    message: '重命名会把两个原本独立的参数 n 和 count 合并成一个绑定',
    affected: parsed.references.filter((ref) => ref.name === 'n'),
    targetReferences: parsed.references.filter((ref) => ref.name === 'count'),
    edits: [],
  });
  assert.equal(planRename(parsed, 'n', 'n').reason, 'no-op');
  assert.equal(planRename(parsed, 'missing', 'x').reason, 'missing-source');
  assert.equal(planRename(parsed, 'n', '1bad').reason, 'invalid-target-name');
  assert.equal(planRename(parsed, '1bad', 'x').reason, 'invalid-source-name');
});

test('rename touches nested and plural references but not literals', () => {
  const source = "{n, plural, one{'{n}' {n} {m}} other{{n, plural, other{{n}}}}}";
  const parsed = parseMessage(source, {locale: 'en'});
  const plan = planRename(parsed, 'n', 'total');
  assert.equal(plan.ok, true);
  assert.equal(plan.text, "{total, plural, one{'{n}' {total} {m}} other{{total, plural, other{{total}}}}}");
  assert.equal(plan.affected.length, 4);
});

test('rename across languages preserves different category sets', () => {
  const en = parseMessage('{n, plural, one{1 item} other{{n} items}}', {locale: 'en'});
  const zh = parseMessage('{n, plural, other{{n} 件}}', {locale: 'zh'});
  const enPlan = planRename(en, 'n', 'total');
  const zhPlan = planRename(zh, 'n', 'total');
  assert.equal(enPlan.text, '{total, plural, one{1 item} other{{total} items}}');
  assert.equal(zhPlan.text, '{total, plural, other{{total} 件}}');
  assert.equal(planRename(parseMessage(enPlan.text, {locale: 'en'}), 'total', 'n').ok, true);
});

test('preview selects exact selectors, categories and falls back to other', () => {
  const source = '{n, plural, =0{none} =1{one thing} one{{n} thing} other{{n} things}}';
  assert.equal(formatMessage(source, {n: 0}, 'en'), 'none');
  assert.equal(formatMessage(source, {n: 1}, 'en'), 'one thing');
  assert.equal(formatMessage(source, {n: 2}, 'en'), '2 things');
  assert.equal(formatMessage(source, {n: 10}, 'en'), '10 things');
  const zh = '{n, plural, other{{n} 件}}';
  assert.equal(formatMessage(zh, {n: 1}, 'zh'), '1 件');
});

test('formatMessage throws for invalid input', () => {
  assert.throws(() => formatMessage('{n, plural, one{a}', {n: 1}), (error) => {
    assert.equal(error.code, 'SYNTAX_ERROR');
    assert.ok(error.errors.length > 0);
    return true;
  });
});

test('describeParsed exposes serialisable offsets for highlighting', () => {
  const parsed = parseMessage("{n, plural, one{'{n}' {n}} other{{n}}}", {locale: 'en'});
  const described = describeParsed(parsed);
  assert.deepEqual(described.references.map((ref) => [ref.start, ref.end]), [
    [1, 2],
    [23, 24],
    [34, 35],
  ]);
  assert.deepEqual(described.literals.map((lit) => [lit.start, lit.end, lit.value]), [
    [16, 21, '{n}'],
  ]);
});
