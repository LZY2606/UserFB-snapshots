// Regression tests for the two safe-regex entry points.
//
// All regex material below is short, deliberately meaningless syntax: the
// point is to exercise tree shapes, not any business pattern. The suite uses
// the Node built-in test runner; every behavioral assertion goes through
// `check` from taskcheck.mjs so the runner records both the assertion count
// and normal completion.

import { test } from 'node:test';
import { createRequire } from 'node:module';
import { check } from './taskcheck.mjs';

const require = createRequire(import.meta.url);
const analyze = require('../index.js');

// Drive a fresh session to completion with a fixed per-call node budget.
function runAll (expr, opts, budget) {
    const session = analyze.createSession(expr, opts);
    let report = session.snapshot();
    while (!report.done) report = session.step(budget);
    return report;
}

function sameReport (a, b, message) {
    check(JSON.stringify(a) === JSON.stringify(b), message);
}

function expectThrow (fn, ErrorCtor, message) {
    let caught = null;
    try { fn(); }
    catch (err) { caught = err; }
    check(caught instanceof ErrorCtor, message);
}

test('different step budgets yield the same evidence order and conclusion', () => {
    const cases = [
        ['a?', {}],
        ['a?|b?', { maxRepetitions: 1, maxEvidence: 8 }],
        ['(x+x+)+y', {}],
        ['((a+)|b)*', { maxRepetitions: 25, maxEvidence: 32 }],
        ['a?a?a?a?', { maxRepetitions: 2, maxEvidence: 4 }],
        ['(a+)|(b+)+', { maxRepetitions: 25, maxEvidence: 32 }],
    ];
    const budgets = [1, 2, 3, 5, 1000];

    for (const [expr, opts] of cases) {
        const reference = runAll(expr, opts, 1000);
        for (const budget of budgets) {
            const report = runAll(expr, opts, budget);
            sameReport(report, reference,
                expr + ' budget ' + budget + ' matches the reference report');
        }
    }
});

test('pause and resume append evidence without revisiting checked nodes', () => {
    const session = analyze.createSession('(x+x+)+y', {
        maxRepetitions: 25, maxEvidence: 32,
    });

    const initial = session.snapshot();
    check(initial.done === false, 'a fresh session is not done');
    check(initial.safe === null, 'safe is null while unfinished');
    check(Array.isArray(initial.evidence) && initial.evidence.length === 0,
        'a fresh session has no evidence yet');

    const seen = [];
    let report = initial;
    let steps = 0;
    while (!report.done) {
        report = session.step(1);
        steps++;
        check(steps < 1000, 'the fixed tree terminates under single-node steps');
        // Each report's evidence must be an append-only prefix extension of
        // the previous one: a visited node never produces evidence twice.
        check(report.evidence.length >= seen.length,
            'evidence only grows while resuming');
        for (let i = 0; i < seen.length; i++) {
            check(JSON.stringify(report.evidence[i]) === JSON.stringify(seen[i]),
                'earlier evidence keeps its position and content');
        }
        seen.push(...report.evidence.slice(seen.length));
        if (!report.done) {
            check(report.safe === null, 'safe stays null until every node is checked');
        }
    }

    check(report.safe === false, 'the nested-repetition pattern is unsafe');
    sameReport(report, runAll('(x+x+)+y', {}, 1000),
        'one-node steps reach the same final report as a large budget');

    // Further steps on a finished session return the same report.
    sameReport(session.step(5), report, 'stepping after completion is stable');
});

test('an illegal step call throws RangeError and never mutates the session', () => {
    const illegal = [0, -1, -7, 1.5, NaN, Infinity, -Infinity, '1', null, undefined, true, []];
    const session = analyze.createSession('a?|b?', { maxRepetitions: 1 });
    const parallel = analyze.createSession('a?|b?', { maxRepetitions: 1 });

    for (const bad of illegal) {
        const before = session.snapshot();
        expectThrow(() => session.step(bad), RangeError,
            'budget ' + String(bad) + ' is rejected with RangeError');
        sameReport(session.snapshot(), before,
            'rejected budget ' + String(bad) + ' leaves the session unchanged');
    }

    // A legal call after the rejected ones still resumes exactly where a
    // untouched parallel session would.
    sameReport(session.step(2), parallel.step(2),
        'legal steps after invalid calls follow the untouched trajectory');
});

test('snapshots are independent detached copies', () => {
    const session = analyze.createSession('(a+)+', { maxEvidence: 8 });
    const first = session.snapshot();
    session.step(3);
    const second = session.snapshot();

    check(first.done === false, 'the older snapshot keeps its own status');
    first.done = true;
    first.safe = true;
    first.evidence.push({ forged: true });
    if (second.evidence[0]) second.evidence[0].kind = 'tampered';

    const third = session.snapshot();
    check(third.done === second.done, 'mutating a snapshot cannot touch the session');
    check(third.evidence.length === second.evidence.length,
        'session evidence is unaffected by snapshot tampering');
    if (third.evidence[0]) {
        check(third.evidence[0].kind !== 'tampered',
            'nested snapshot content is detached from the session');
    }
});

test('malformed syntax is a SyntaxError result at construction', () => {
    const malformed = ['(', '*x', '[abc', 'hey(yoo))', '?', '(?>hellow)'];
    for (const expr of malformed) {
        expectThrow(() => analyze.createSession(expr), SyntaxError,
            expr + ' is rejected as a SyntaxError');
    }

    // The two failure modes stay distinguishable.
    let syntaxError = null;
    try { analyze.createSession('('); }
    catch (err) { syntaxError = err; }
    check(syntaxError instanceof SyntaxError && !(syntaxError instanceof RangeError),
        'parse failures are SyntaxError, not RangeError');
});

test('depth follows each branch ancestor chain; repetitions count across the tree', () => {
    const nested = runAll('(a+)+', {}, 1000);
    check(nested.safe === false, 'nested repetition is unsafe');
    const depthEntry = nested.evidence.find((e) => e.kind === 'depth');
    check(Boolean(depthEntry), 'nested repetition produces depth evidence');
    check(depthEntry.value === 2, 'depth counts actual ancestor repetitions plus itself');
    check(depthEntry.ancestorPath.length === 1, 'the outer repetition is the ancestor path');
    check(depthEntry.ancestors.length === 1, 'ancestor references are attached');
    check(depthEntry.path.length > 0, 'the offending node has a tree path');

    const sibling = runAll('a?|b?', { maxRepetitions: 1 }, 1000);
    check(sibling.safe === false, 'cross-branch repetitions still share one total');
    check(sibling.evidence.every((e) => e.kind === 'repetitions'),
        'separate branches do not create repetition depth');
    check(sibling.evidence[0].value === 2, 'the total counter spans alternative branches');
    check(sibling.stats.repetitionCount === 2, 'both repetitions were counted once');

    const separateChains = runAll('(a+)|b?', {}, 1000);
    check(separateChains.safe === true,
        'one repetition per branch is depth-safe even across two branches');

    const branchPick = runAll('(a+)|(b+)+', {}, 1000);
    check(branchPick.safe === false, 'only the branch nesting repetitions is risky');
    check(branchPick.evidence.every((e) => e.branch === 1),
        'depth evidence points at the branch that contains the nesting');

    const total = runAll('a?a?a?', { maxRepetitions: 2 }, 1000);
    const repEntry = total.evidence.find((e) => e.kind === 'repetitions');
    check(Boolean(repEntry) && repEntry.value === 3,
        'the repetition total is a single cross-tree counter');
});

test('evidence locates branch, sequence and upper nodes inside repeated choices', () => {
    const report = runAll('((a+)|b)*', {}, 1000);
    check(report.safe === false, 'a repeated choice with a nested repeat is risky');
    const entry = report.evidence.find((e) => e.kind === 'depth');
    check(Boolean(entry), 'depth evidence exists for the choice branch');
    check(entry.branch === 0, 'the evidence names the offending alternative branch');
    check(entry.sequence === 0, 'the evidence names the sequence position');
    check(entry.ancestorPath.length >= 1, 'the enclosing repeated node is located');
    check(entry.path.every((m) => m.type === 'option' || m.type === 'sequence'),
        'every path marker is a branch or a sequence position');
    check(entry.ancestors.every((a) => Array.isArray(a.path)),
        'ancestor references carry their own locator paths');
});

test('the evidence cap truncates the list but not the conclusion', () => {
    const capped = runAll('a?|b?|c?|d?', { maxRepetitions: 1, maxEvidence: 1 }, 1000);
    check(capped.done === true, 'capped sessions still run to completion');
    check(capped.evidence.length === 1, 'the displayed list respects the cap');
    check(capped.stats.evidenceTruncated === true, 'truncation is flagged in stats');
    check(capped.stats.violationCount === 3, 'violations beyond the cap are still counted');
    check(capped.safe === false, 'the final conclusion stays accurate');

    const uncapped = runAll('a?|b?|c?|d?', { maxRepetitions: 1, maxEvidence: 32 }, 1000);
    check(uncapped.evidence.length === 3, 'without the cap every violation is shown');
    check(uncapped.safe === capped.safe, 'cap or not, the conclusion is the same');

    const zeroCap = runAll('(a+)+', { maxEvidence: 0 }, 1000);
    check(zeroCap.evidence.length === 0, 'a zero cap shows no evidence rows');
    check(zeroCap.stats.violationCount >= 1, 'the hidden violation still counts');
    check(zeroCap.safe === false, 'hidden evidence cannot mask an unsafe regex');
});

test('multiple sessions interleave without sharing progress', () => {
    const a = analyze.createSession('(x+x+)+y', {});
    const b = analyze.createSession('a?|b?', { maxRepetitions: 1 });
    const soloA = runAll('(x+x+)+y', {}, 7);
    const soloB = runAll('a?|b?', { maxRepetitions: 1 }, 7);

    let ra = a.snapshot();
    let rb = b.snapshot();
    for (let i = 0; !ra.done || !rb.done; i++) {
        if (!ra.done) ra = a.step(1 + (i % 3));
        if (!rb.done) rb = b.step(1 + ((i + 1) % 2));
    }
    sameReport(ra, soloA, 'interleaved session A ends at its solo result');
    sameReport(rb, soloB, 'interleaved session B ends at its solo result');

    const twin1 = analyze.createSession('(a+)|(b+)+', {});
    const twin2 = analyze.createSession('(a+)|(b+)+', {});
    sameReport(twin1.step(2), twin2.step(2), 'peer sessions advance identically');
    sameReport(twin1.step(1000), twin2.step(1000), 'peer sessions conclude identically');
});

test('legacy boolean entry keeps its original rules and input types', () => {
    check(analyze('a?') === true, 'plain safe string is true');
    check(analyze(/a?b/) === true, 'RegExp input reads the source');
    check(analyze('a?|b?') === true, 'branch repetitions under the default limit are safe');
    check(analyze('a?|b?', { limit: 1 }) === false, 'the legacy limit option still applies');
    check(analyze('(x+x+)+y') === false, 'nested repetition is false');
    check(analyze('(') === false, 'unparseable input is false, not an exception');
    check(analyze('[abc') === false, 'an unterminated class is false');
    check(analyze({ toString: () => 'a?' }) === true,
        'non-RegExp non-string input is still coerced with String()');
    check(typeof analyze.createSession === 'function',
        'the session entry is attached to the same export');
});

test('defaults and RegExp construction match the documented options', () => {
    const defaults = analyze.createSession('a?').step(1000);
    check(defaults.done === true && defaults.safe === true,
        'a simple repetition is safe under the defaults');
    check(defaults.stats.maxRepetitions === 25, 'default repetition budget is 25');
    check(defaults.stats.maxEvidence === 32, 'default evidence cap is 32');

    const fromRegExp = analyze.createSession(/(a+)+/).step(1000);
    check(fromRegExp.safe === false, 'RegExp objects are accepted at construction');

    const unfinished = analyze.createSession('a?b?c?d?e?');
    const oneStep = unfinished.step(1);
    check(oneStep.done === false && oneStep.safe === null,
        'a small budget leaves the session unfinished');
    const finished = unfinished.step(1000);
    check(finished.done === true && finished.safe === true,
        'resuming finishes the remaining nodes only');
});
