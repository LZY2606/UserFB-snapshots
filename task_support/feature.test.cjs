'use strict';

const path = require('node:path');
const { before, test } = require('node:test');
const assert = require('node:assert/strict');

let m;

before(async function () {
  // mustache.js is an ES module; a CommonJS test file loads it dynamically.
  m = (await import(path.join(__dirname, '..', 'mustache.js'))).default;
});

function applyPatches (text, patches) {
  // Local reference implementation, independent of mustache.applyPatches().
  let result = '';
  let cursor = 0;
  for (const patch of patches) {
    assert.ok(patch.start >= cursor, 'patches must be ordered and non-overlapping');
    assert.ok(patch.end >= patch.start, 'patch end must not precede start');
    result += text.slice(cursor, patch.start) + patch.replacement;
    cursor = patch.end;
  }
  return result + text.slice(cursor);
}

function sliceIsUtf16 (text, start, end) {
  // A surrogate pair only counts as one code point; slicing at UTF-16
  // coordinates must never split one into two lone surrogates.
  const sliced = text.slice(start, end);
  return squaredOk(sliced);
}

function squaredOk (s) {
  for (let i = 0; i < s.length; i++) {
    const code = s.charCodeAt(i);
    if (code >= 0xd800 && code <= 0xdbff) {
      const next = s.charCodeAt(i + 1);
      if (!(next >= 0xdc00 && next <= 0xdfff)) return false;
      i++;
    } else if (code >= 0xdc00 && code <= 0xdfff) {
      return false;
    }
  }
  return true;
}

test('renderTrace is exported and its text matches mustache.render', function () {
  assert.equal(typeof m.renderTrace, 'function');
  assert.equal(typeof m.updateTrace, 'function');
  assert.equal(typeof m.applyPatches, 'function');

  const cases = [
    ['a{{b}}c', { b: '<x>' }, {}],
    ['{{#s}}{{v}}{{/s}}', { s: { v: 'q' } }, {}],
    ['{{^s}}none{{/s}}', { s: [] }, {}],
    ['{{#rows}}{{.}},{{/rows}}', { rows: ['x', 'y'] }, {}],
    ['{{#rows}}<{{name}}>{{/rows}}', { rows: [{ name: '<A>' }, { name: 'B' }] }, { row: '{{name}};' }],
    ['  {{>p}}Z', {}, { p: 'l1\nl2' }],
    ['{{a.b}}', { a: { b: 'd' } }, {}],
    ['{{&h}}', { h: '<&>' }, {}],
    ['{{#o}}{{>p}}{{/o}}', { o: { x: '1' } }, { p: 'P{{x}}' }],
    ['é😀{{x}}😀é', { x: '值' }, {}],
    ['{{#s}}{{/s}}', { s: '' }, {}],
    ['{{#o}}{{x}}{{y}}{{/o}}', { o: { x: '1', y: '2' } }, {}]
  ];

  for (const [template, view, partials] of cases) {
    const expected = m.render(template, view, partials);
    const traced = m.renderTrace(template, view, partials);
    assert.equal(traced.text, expected, 'text mismatch for ' + JSON.stringify(template));
    assert.equal(traced.trace.text, expected);
    assert.equal(traced.trace.template, template);
  }
});

test('trace records template tokens, read data paths and UTF-16 output spans', function () {
  const { text, trace } = m.renderTrace('😀Hi {{name}}!', { name: 'A' }, {});
  assert.equal(text, '😀Hi A!');

  const nameRecord = trace.provenance.find(function (entry) { return entry.name === 'name'; });
  assert.ok(nameRecord, 'name token is recorded');
  assert.equal(nameRecord.symbol, 'name');
  assert.equal(text.slice(nameRecord.start, nameRecord.end), 'A');
  // Emoji before the value is one code point but two UTF-16 units.
  assert.equal(nameRecord.start, 5);
  assert.equal(nameRecord.end, 6);
  const read = nameRecord.directReads[0];
  assert.deepEqual(read.path, ['name']);
  assert.equal(read.via, 'own');
  assert.equal(read.fromParent, false);

  const textBefore = trace.provenance.find(function (entry) { return entry.symbol === 'text'; });
  assert.equal(text.slice(textBefore.start, textBefore.end), '😀Hi ');
  assert.ok(squaredOk(text.slice(textBefore.start, textBefore.end)));
});

test('parent-context fallback and same-name fields are distinguished', function () {
  const template = '{{#child}}[{{title}}]{{/child}}';

  // Fallback: child has no own title, so the parent value is used.
  const fallback = m.renderTrace(template, { title: 'P', child: {} }, {});
  assert.equal(fallback.text, '[P]');
  const fallbackRead = fallback.trace.provenance
    .find(function (entry) { return entry.name === 'title'; }).directReads[0];
  assert.deepEqual(fallbackRead.path, ['title'], 'the parent path is recorded, not child.title');
  assert.equal(fallbackRead.via, 'parent');
  assert.equal(fallbackRead.fromParent, true);
  assert.deepEqual(fallbackRead.candidates, [['child', 'title'], ['title']]);

  // The parent value is live while the child scope does not shadow it.
  let updated = m.updateTrace(fallback.trace, { title: 'P2', child: {} }, ['title']);
  assert.equal(updated.text, '[P2]');
  assert.equal(updated.reason, 'local');

  // A new child field shadows the parent value, even though the parent field
  // itself did not change.
  updated = m.updateTrace(fallback.trace, { title: 'P', child: { title: 'NEW' } }, ['child.title']);
  assert.equal(updated.text, '[NEW]');

  // An unrelated child field must not touch the rendered value.
  updated = m.updateTrace(fallback.trace, { title: 'P', child: { other: 'q' } }, ['child.other']);
  assert.equal(updated.text, '[P]');
  assert.equal(updated.reason, 'no-changes');

  // Own field: a parent change must not re-render the child's own value.
  const own = m.renderTrace(template, { title: 'P', child: { title: 'C' } }, {});
  assert.equal(own.text, '[C]');
  const ownRead = own.trace.provenance
    .find(function (entry) { return entry.name === 'title'; }).directReads[0];
  assert.deepEqual(ownRead.path, ['child', 'title']);
  assert.equal(ownRead.via, 'own');

  let ownUpdate = m.updateTrace(own.trace, { title: 'P2', child: { title: 'C' } }, ['title']);
  assert.equal(ownUpdate.text, '[C]');
  assert.equal(ownUpdate.reason, 'no-changes');

  ownUpdate = m.updateTrace(own.trace, { title: 'P', child: { title: 'C2' } }, ['child.title']);
  assert.equal(ownUpdate.text, '[C2]');
});

test('an empty section becoming non-empty rerenders only that region', function () {
  const template = 'A{{#x}}[{{y}}]{{/x}}B{{z}}C';
  const initial = m.renderTrace(template, { x: [], z: '1' }, {});
  assert.equal(initial.text, 'AB1C');

  const updated = m.updateTrace(initial.trace, { x: [{ y: 'Y' }], z: '2' }, ['x', 'z']);
  assert.equal(updated.text, 'A[Y]B2C');
  assert.equal(updated.reason, 'local');
  // Two patches, both in the coordinates of the old text.
  assert.deepEqual(updated.patches, [
    { start: 1, end: 1, replacement: '[Y]' },
    { start: 2, end: 3, replacement: '2' }
  ]);
  assert.equal(applyPatches(initial.text, updated.patches), updated.text);

  // Trailing output spans move correctly after the insertion.
  const tail = updated.trace.provenance.find(function (entry) { return entry.name === 'z'; });
  assert.equal(updated.text.slice(tail.start, tail.end), '2');

  // Shrinking back to empty removes exactly the section output.
  const shrunk = m.updateTrace(updated.trace, { x: [], z: '2' }, ['x']);
  assert.equal(shrunk.text, 'AB2C');
  assert.equal(applyPatches(updated.text, shrunk.patches), shrunk.text);
});

test('a repeated partial is expanded independently per occurrence', function () {
  const partials = { p: '[{{v}}]' };
  const initial = m.renderTrace('{{>p}}|{{>p}}', { v: '1' }, partials);
  assert.equal(initial.text, '[1]|[1]');
  // Two distinct expansions of the same partial carry distinct identities.
  assert.equal(initial.trace.expansions.length, 2);
  const ids = initial.trace.expansions.map(function (e) { return e.id; });
  assert.equal(new Set(ids).size, 2);

  const updated = m.updateTrace(initial.trace, { v: 'NEW' }, ['v']);
  assert.deepEqual(updated.patches, [
    { start: 0, end: 3, replacement: '[NEW]' },
    { start: 4, end: 7, replacement: '[NEW]' }
  ]);
  assert.equal(updated.text, '[NEW]|[NEW]');
  assert.equal(applyPatches(initial.text, updated.patches), updated.text);
});

test('replacement coordinates around emoji are UTF-16 and never split a pair', function () {
  const template = '😀{{a}}🎉{{b}}🚀';
  const initial = m.renderTrace(template, { a: '1', b: '2' }, {});
  assert.equal(initial.text, '😀1🎉2🚀');
  assert.equal(initial.text.length, 8, 'UTF-16 length includes surrogate pairs');

  const updated = m.updateTrace(initial.trace, { a: 'XX', b: 'YY' }, ['a', 'b']);
  assert.deepEqual(updated.patches, [
    { start: 2, end: 3, replacement: 'XX' },
    { start: 5, end: 6, replacement: 'YY' }
  ]);
  for (const patch of updated.patches) {
    assert.ok(sliceIsUtf16(initial.text, patch.start, patch.end),
      'patch ' + JSON.stringify(patch) + ' splits a surrogate pair');
  }
  assert.equal(initial.text.slice(2, 3), '1');
  assert.equal(applyPatches(initial.text, updated.patches), '😀XX🎉YY🚀');

  // The trace's own span for each value is also UTF-16 based.
  const aEntry = initial.trace.provenance.find(function (entry) { return entry.name === 'a'; });
  assert.equal(initial.text.slice(aEntry.start, aEntry.end), '1');
  assert.equal(m.applyPatches(initial.text, updated.patches), '😀XX🎉YY🚀');
});

test('lambdas are refused before they are called in the normal mode', function () {
  let valueCalls = 0;
  const valueView = { x: function () { valueCalls++; return 'hi'; } };
  assert.throws(function () {
    m.renderTrace('{{x}}', valueView, {});
  }, function (error) {
    assert.equal(error.code, 'TRACE_LAMBDA_UNSUPPORTED');
    return true;
  });
  assert.equal(valueCalls, 0, 'the value lambda must not be invoked');

  let sectionCalls = 0;
  const sectionView = { s: function () { sectionCalls++; return 'z'; } };
  assert.throws(function () {
    m.renderTrace('{{#s}}A{{/s}}', sectionView, {});
  }, function (error) {
    assert.equal(error.code, 'TRACE_LAMBDA_UNSUPPORTED');
    return true;
  });
  assert.equal(sectionCalls, 0, 'the section lambda must not be invoked');
});

test('opaqueLambdas fully replays every update and marks the degradation', function () {
  let calls = 0;
  const view = { x: function () { calls++; return 'v' + calls; } };
  const config = { opaqueLambdas: true };

  const initial = m.renderTrace('{{x}}', view, {}, config);
  assert.equal(initial.text, 'v1');
  assert.equal(calls, 1);
  assert.equal(initial.trace.opaqueLambdas, true);
  assert.equal(initial.trace.lambdaPolicy, 'opaque-replay');
  assert.equal(initial.trace.degraded.reason, 'opaqueLambdas');
  assert.equal(initial.trace.guarantees.fullReplay, true);
  // It explicitly makes no promise that any lambda or partial is skipped.
  assert.equal(initial.trace.guarantees.skipsLambdas, false);

  // Even with a change that would otherwise be local, the root template is
  // replayed and the lambda is called again.
  const updated = m.updateTrace(initial.trace, view, []);
  assert.equal(updated.text, 'v2');
  assert.equal(calls, 2);
  assert.equal(updated.reason, 'opaqueLambdas');
  assert.equal(updated.degraded.reason, 'opaqueLambdas');
  assert.equal(updated.trace.lambdaCalls.length, 1, 'the replay recorded the lambda call');
  assert.equal(applyPatches(initial.text, updated.patches), updated.text);
});

test('opaqueLambdas refuses lambdas that mutate the view or partials', function () {
  const mutating = { n: 0, x: function () { this.n = 1; return 'm'; } };
  assert.throws(function () {
    m.renderTrace('{{x}}', mutating, {}, { opaqueLambdas: true });
  }, function (error) {
    assert.equal(error.code, 'TRACE_LAMBDA_MUTATED_VIEW');
    return true;
  });
});

test('in normal mode an unrelated partial is not re-executed by a full render+diff', function () {
  const loads = [];
  const partials = function (name) {
    loads.push(name);
    return name === 'a' ? 'A{{x}}' : 'B{{y}}';
  };

  const view = { rows: [{ x: '1', y: '2' }, { x: '3', y: '4' }] };
  const initial = m.renderTrace('{{#rows}}{{>a}}|{{>b}}{{/rows}}', view, partials);
  assert.equal(initial.text, 'A1|B2A3|B4');
  assert.deepEqual(loads, ['a', 'b', 'a', 'b']);
  const initialLoads = loads.length;

  // Only a.x of the first row changed. That first row re-renders and therefore
  // re-loads `a` once, but `b` (the unrelated partial) is never loaded again.
  // A "render everything, then diff" implementation would double the count to
  // four extra loads (a,b,a,b); this implementation performs exactly one.
  const updated = m.updateTrace(initial.trace,
    { rows: [{ x: '9', y: '2' }, { x: '3', y: '4' }] }, ['rows.0.x']);
  assert.equal(updated.text, 'A9|B2A3|B4');
  assert.equal(updated.reason, 'local');
  const newLoads = loads.slice(initialLoads);
  assert.deepEqual(newLoads, ['a'], 'only the affected partial expansion is loaded');
  assert.equal(loads.filter(function (n) { return n === 'b'; }).length, 2,
    'the unrelated partial keeps its original expansion count');
  assert.equal(applyPatches(initial.text, updated.patches), updated.text);

  // A second update of the other row's y loads only `b`.
  const loadsBefore = loads.length;
  const second = m.updateTrace(updated.trace,
    { rows: [{ x: '9', y: '2' }, { x: '3', y: '8' }] }, ['rows.1.y']);
  assert.equal(second.text, 'A9|B2A3|B8');
  assert.deepEqual(loads.slice(loadsBefore), ['b']);
});

test('array order or length changes rerender that section without stale indices', function () {
  const template = '{{#rows}}<{{name}}>{{/rows}}|{{tail}}';
  const initial = m.renderTrace(template, { rows: [{ name: 'a' }, { name: 'b' }, { name: 'c' }], tail: 'T' }, {});
  assert.equal(initial.text, '<a><b><c>|T');

  // Reordering must not reuse the old per-index dependencies.
  const reordered = m.updateTrace(initial.trace,
    { rows: [{ name: 'b' }, { name: 'a' }, { name: 'c' }], tail: 'T' }, ['rows']);
  assert.equal(reordered.text, '<b><a><c>|T');
  assert.equal(reordered.reason, 'local');

  // Appending a row rerenders the section as one region; the tail after it
  // keeps its position after the growth.
  const appended = m.updateTrace(initial.trace,
    { rows: [{ name: 'a' }, { name: 'b' }, { name: 'c' }, { name: 'd' }], tail: 'T' }, ['rows.3']);
  assert.equal(appended.text, '<a><b><c><d>|T');
  assert.deepEqual(appended.patches, [{ start: 0, end: 9, replacement: '<a><b><c><d>' }]);
  const tail = appended.trace.provenance.find(function (entry) { return entry.name === 'tail'; });
  assert.equal(appended.text.slice(tail.start, tail.end), 'T');
  assert.equal(applyPatches(initial.text, appended.patches), appended.text);

  // Shrinking rerenders the section; no old index dependency survives.
  const shrunk = m.updateTrace(initial.trace,
    { rows: [{ name: 'z' }], tail: 'T' }, ['rows']);
  assert.equal(shrunk.text, '<z>|T');
});

test('nested affected areas rerender only the outermost necessary region', function () {
  const template = '{{#outer}}A{{a}}B{{#inner}}C{{b}}D{{/inner}}E{{c}}F{{/outer}}|{{tail}}';
  const view = { outer: { a: '1', inner: { b: '2' }, c: '3' }, tail: 'T' };
  const initial = m.renderTrace(template, view, {});
  assert.equal(initial.text, 'A1BC2DE3F|T');

  // Inner-only change: local to the inner token.
  const inner = m.updateTrace(initial.trace,
    { outer: { a: '1', inner: { b: '9' }, c: '3' }, tail: 'T' }, ['outer.inner.b']);
  assert.equal(inner.text, 'A1BC9DE3F|T');
  assert.deepEqual(inner.patches, [{ start: 4, end: 5, replacement: '9' }]);

  // Section membership change plus a nested field change. The inner section
  // is what became affected, so it is rendered once as a single region.
  const both = m.updateTrace(initial.trace,
    { outer: { a: '1', inner: { b: 'Y' }, c: '3' }, tail: 'T' },
    ['outer.inner', 'outer.inner.b']);
  assert.equal(both.text, 'A1BCYDE3F|T');
  assert.equal(both.regions.length, 1, 'one region, not one per affected token');
  assert.equal(both.regions[0].start, 3);
  assert.equal(both.regions[0].end, 6);
  assert.equal(applyPatches(initial.text, both.patches), both.text);

  // When the outer section itself changes together with a nested field, the
  // nested region collapses into the outermost one.
  const outer = m.updateTrace(initial.trace,
    { outer: { a: 'X', inner: { b: 'Y' }, c: 'Z' }, tail: 'T' },
    ['outer', 'outer.inner.b']);
  assert.equal(outer.text, 'AXBCYDEZF|T');
  assert.equal(outer.regions.length, 1, 'only the outermost region is rendered');
  assert.equal(outer.regions[0].start, 0);
  assert.equal(outer.regions[0].end, 9);
  assert.equal(applyPatches(initial.text, outer.patches), outer.text);

  // A later unrelated token after the replaced region keeps valid coordinates.
  const later = m.updateTrace(outer.trace,
    { outer: { a: 'X', inner: { b: 'Y' }, c: 'Z' }, tail: 'TT' }, ['tail']);
  assert.equal(later.text, 'AXBCYDEZF|TT');
  const tailEntry = later.trace.provenance.find(function (entry) { return entry.name === 'tail'; });
  assert.equal(later.text.slice(tailEntry.start, tailEntry.end), 'TT');
  assert.equal(applyPatches(outer.text, later.patches), later.text);
});

test('a missing section or field becomes visible when it appears later', function () {
  const missingSection = m.renderTrace('A{{#x}}[{{y}}]{{/x}}B{{z}}', { z: '1' }, {});
  assert.equal(missingSection.text, 'AB1');
  // No section name record exists yet, but its absence is recorded.
  const missingRead = missingSection.trace.provenance
    .find(function (entry) { return entry.name === 'x'; });
  assert.ok(missingRead, 'the attempted section lookup is recorded');
  assert.equal(missingRead.directReads[0].via, 'missing');

  const appeared = m.updateTrace(missingSection.trace, { x: { y: 'Y' }, z: '1' }, ['x']);
  assert.equal(appeared.text, 'A[Y]B1');
  assert.equal(appeared.reason, 'local');
  assert.equal(applyPatches(missingSection.text, appeared.patches), appeared.text);

  // A previously missing field inside an existing scope.
  const missingField = m.renderTrace('{{#child}}[{{title}}]{{/child}}', { child: {} }, {});
  assert.equal(missingField.text, '[]');
  const fieldRead = missingField.trace.provenance
    .find(function (entry) { return entry.name === 'title'; }).directReads[0];
  assert.equal(fieldRead.via, 'missing');
  // The lookup was tried in the child scope and then the root scope.
  assert.deepEqual(fieldRead.candidates, [['child', 'title'], ['title']]);
  const populated = m.updateTrace(missingField.trace, { child: { title: 'T' } }, ['child.title']);
  assert.equal(populated.text, '[T]');
});

test('an inverted section appears and disappears with its condition', function () {
  const empty = m.renderTrace('A{{^x}}none{{/x}}B', {}, {});
  assert.equal(empty.text, 'AnoneB');
  const present = m.updateTrace(empty.trace, { x: 1 }, ['x']);
  assert.equal(present.text, 'AB');
  assert.deepEqual(present.patches, [{ start: 1, end: 5, replacement: '' }]);
  assert.equal(applyPatches(empty.text, present.patches), present.text);

  const unrelated = m.updateTrace(empty.trace, { q: 1 }, ['q']);
  assert.equal(unrelated.text, 'AnoneB');
  assert.equal(unrelated.reason, 'no-changes');
});

test('provenance for every rendered array item stays addressable after an update', function () {
  const template = '{{#rows}}[{{n}}]{{/rows}}{{tail}}';
  const initial = m.renderTrace(template, { rows: [{ n: 'a' }, { n: 'b' }], tail: 'T' }, {});
  const first = m.updateTrace(initial.trace,
    { rows: [{ n: 'A' }, { n: 'b' }], tail: 'T' }, ['rows.0.n']);
  assert.equal(first.text, '[A][b]T');

  // The untouched second item still has its own current provenance.
  const secondN = first.trace.records.filter(function (entry) {
    return entry.name === 'n';
  });
  assert.equal(secondN.length, 2);
  assert.ok(secondN.every(function (entry) { return !entry.outputStale; }));
  const paths = secondN.map(function (entry) { return entry.directReads[0].path; });
  assert.ok(paths.some(function (p) { return p[0] === 'rows' && p[1] === 1 && p[2] === 'n'; }),
    'the untouched item keeps its own rows.1.n dependency');
  assert.ok(paths.some(function (p) { return p[0] === 'rows' && p[1] === 0 && p[2] === 'n'; }));

  // A second update touches the other item, in the right scope.
  const second = m.updateTrace(first.trace,
    { rows: [{ n: 'A' }, { n: 'B' }], tail: 'TT' }, ['rows.1.n', 'tail']);
  assert.equal(second.text, '[A][B]TT');
  assert.equal(applyPatches(first.text, second.patches), second.text);
});

test('a section resolved in a parent scope is not rerendered for descendant-only changes', function () {
  const template = '{{#outer}}{{#items}}<{{name}}>{{/items}}{{/outer}}';
  const view = { items: [{ name: 'a' }, { name: 'b' }], outer: { tag: 'x' } };
  const initial = m.renderTrace(template, view, {});
  assert.equal(initial.text, '<a><b>');
  const itemsRead = initial.trace.provenance
    .find(function (entry) { return entry.name === 'items'; }).directReads[0];
  assert.equal(itemsRead.via, 'parent');

  const localChange = m.updateTrace(initial.trace,
    { items: [{ name: 'a' }, { name: 'c' }], outer: { tag: 'x' } }, ['items.1.name']);
  assert.equal(localChange.text, '<a><c>');
  // Only the changed item, not the whole outer section.
  assert.deepEqual(localChange.patches, [{ start: 4, end: 5, replacement: 'c' }]);

  const reorder = m.updateTrace(initial.trace,
    { items: [{ name: 'b' }, { name: 'a' }], outer: { tag: 'x' } }, ['items']);
  assert.equal(reorder.text, '<b><a>');
});

test('empty sections survive chained updates so later growth is still detected', function () {
  const template = '{{#rows}}{{>p}}|{{>q}}{{/rows}}{{tail}}';
  const partials = { p: 'P{{#sub}}{{k}}{{/sub}}:{{v}}', q: 'Q{{name}}' };
  let trace = m.renderTrace(template, { rows: [], tail: 'T0', name: 'N1' }, partials).trace;
  let text = trace.text;
  assert.equal(text, 'T0');

  const first = m.updateTrace(trace, { rows: [], tail: 'T1', name: 'N1' }, ['tail']);
  assert.equal(first.text, 'T1');
  trace = first.trace;
  text = first.text;

  // The empty section's zero-length record must survive, so a later growth
  // is still localised (not lost as "no changes").
  const grown = m.updateTrace(trace, { rows: [{ sub: {}, name: 'z' }], tail: 'T1', name: 'N1' }, ['rows']);
  assert.equal(grown.text, 'P:|QzT1');
  assert.equal(grown.reason, 'local');
  assert.equal(applyPatches(text, grown.patches), grown.text);
  trace = grown.trace;
  text = grown.text;

  const later = m.updateTrace(trace, { rows: [{ sub: {}, name: 'z' }], tail: 'T2', name: 'N1' }, ['tail']);
  assert.equal(later.text, 'P:|QzT2');
  assert.equal(applyPatches(text, later.patches), later.text);
});

test('the trace produced by updateTrace can be used for further updates', function () {
  const initial = m.renderTrace('{{a}}|{{b}}', { a: '1', b: '2' }, {});
  let trace = initial.trace;
  let text = initial.text;

  const steps = [
    [{ a: '11', b: '2' }, ['a']],
    [{ a: '11', b: '22' }, ['b']],
    [{ a: '111', b: '222' }, ['a', 'b']]
  ];
  const expected = ['11|2', '11|22', '111|222'];

  steps.forEach(function (step, index) {
    const updated = m.updateTrace(trace, step[0], step[1]);
    assert.equal(updated.text, expected[index]);
    assert.equal(applyPatches(text, updated.patches), updated.text);
    trace = updated.trace;
    text = updated.text;
  });
});

test('recursive partials update each expansion independently', function () {
  const partials = { tree: '{{name}}{{#kids}}[{{>tree}}]{{/kids}}' };
  const view = { name: 'a', kids: [{ name: 'b', kids: [] }, { name: 'c', kids: [] }] };
  const initial = m.renderTrace('{{>tree}}', view, partials);
  assert.equal(initial.text, m.render('{{>tree}}', view, partials));

  const first = m.updateTrace(initial.trace,
    { name: 'a', kids: [{ name: 'B', kids: [] }, { name: 'c', kids: [] }] }, ['kids.0.name']);
  assert.equal(first.text, 'a[B][c]');
  assert.deepEqual(first.patches, [{ start: 2, end: 3, replacement: 'B' }]);

  const second = m.updateTrace(first.trace,
    { name: 'a', kids: [{ name: 'B', kids: [] }, { name: 'C', kids: [] }] }, ['kids.1.name']);
  assert.equal(second.text, 'a[B][C]');
  assert.equal(applyPatches(first.text, second.patches), second.text);
});

test('stale templates, partial dictionaries and escape configuration are rejected', function () {
  // Template mutated after the trace was built.
  const t1 = m.renderTrace('{{a}}', { a: '1' }, {});
  t1.trace.template = '{{a}}!';
  assert.throws(function () {
    m.updateTrace(t1.trace, { a: '2' }, ['a']);
  }, function (error) {
    assert.equal(error.code, 'TRACE_STALE_TEMPLATE');
    return true;
  });

  // A different template passed in the bindings.
  const t2 = m.renderTrace('{{a}}', { a: '1' }, {});
  assert.throws(function () {
    m.updateTrace(t2.trace, { a: '2' }, ['a'], { template: '{{b}}' });
  }, function (error) {
    assert.equal(error.code, 'TRACE_STALE_TEMPLATE');
    return true;
  });

  // Partial dictionary contents changed after the trace was built.
  const partials = { p: '{{a}}' };
  const t3 = m.renderTrace('{{>p}}', { a: '1' }, partials);
  partials.p = '{{b}}';
  assert.throws(function () {
    m.updateTrace(t3.trace, { a: '2' }, ['a']);
  }, function (error) {
    assert.equal(error.code, 'TRACE_STALE_PARTIALS');
    return true;
  });

  // Ambient escape override after the trace was built.
  const t4 = m.renderTrace('{{a}}', { a: '<1>' }, {});
  const originalEscape = m.escape;
  m.escape = function (value) { return '[' + value + ']'; };
  try {
    assert.throws(function () {
      m.updateTrace(t4.trace, { a: '2' }, ['a']);
    }, function (error) {
      assert.equal(error.code, 'TRACE_STALE_CONFIG');
      return true;
    });
  } finally {
    m.escape = originalEscape;
  }

  // A stale trace is still usable without mutation.
  assert.equal(m.updateTrace(t4.trace, { a: '&amp;' }, ['a']).text, '&amp;amp;');
});

test('patch application example: reduce old text with the returned patches', function () {
  const initial = m.renderTrace('{{greeting}}, {{#items}}{{name}};{{/items}}!', {
    greeting: 'Hello',
    items: [{ name: 'A' }, { name: 'B' }]
  }, {});
  assert.equal(initial.text, 'Hello, A;B;!');

  const updated = m.updateTrace(initial.trace, {
    greeting: 'Hi',
    items: [{ name: 'A' }, { name: 'C' }, { name: 'D' }]
  }, ['greeting', 'items']);

  // A short, explicit application of every patch to the old text.
  let result = '';
  let cursor = 0;
  for (const patch of updated.patches) {
    result += initial.text.slice(cursor, patch.start);
    result += patch.replacement;
    cursor = patch.end;
  }
  result += initial.text.slice(cursor);

  assert.equal(result, updated.text);
  assert.equal(result, m.render(initial.trace.template, {
    greeting: 'Hi',
    items: [{ name: 'A' }, { name: 'C' }, { name: 'D' }]
  }, {}));
  assert.equal(m.applyPatches(initial.text, updated.patches), updated.text);
});
