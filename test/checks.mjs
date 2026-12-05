// test/checks.mjs — required verification entry consumed by task_support/run-checks.mjs.
//
// Exports `checks` with exactly three groups named normal / counterexample / recovery
// (matching materials/cases.json). Every group drives the REAL implementations:
//   * src/js/quantity-core.mjs  — the exact BigInt rational state machine (QuantityField)
//   * src/js/quantity-input.js  — the reusable DOM component, driven through a minimal DOM
//                                 shim for event wiring (real browser steps are in README.md
//                                 and test/browser-smoke.mjs)
//   * the Java service          — compiled on demand and invoked via its JSONL CLI
//                                 (com.quantlab.quantity.QuantityCli), one real JVM process
//
// The runner supplies c.equal(actual, expected, message) (deep strict equality) and
// c.ok(condition, message); each group performs many assertions.

import {
  QuantityField,
  classifyInput,
  toMillimetres,
  fromMillimetres,
  Rational,
} from '../src/js/quantity-core.mjs';
import { QuantityInput } from '../src/js/quantity-input.js';
import { javaCliBatch } from './java-bridge.mjs';
import { installMiniDom, createMount } from './dom-shim.mjs';

// Minimal DOM so the real QuantityInput class can be constructed and event-driven in Node.
installMiniDom();

function javaBatch(requests) {
  const results = javaCliBatch(requests);
  return Object.fromEntries(results.map((r) => [r.id ?? `${r.op}:${r.text}:${r.unit}`, r]));
}

// --------------------------------------------------------------------------- normal

async function runNormal(c) {
  // --- materials/cases.json normal: text "1", unit inch, switch to mm ---------------
  const field = new QuantityField({ unit: 'inch', decimals: 4 });
  c.equal(field.unit, 'inch', 'normal: initial display unit is inch');
  const parsed = field.setText('1');
  c.equal(parsed.kind, 'complete', 'normal: "1" is a complete number');
  c.equal(field.liveMm.toFractionString(), '127/5',
    'normal: 1 inch parses to exactly 127/5 mm (25.4 mm by definition)');

  const switched = field.switchUnit('mm');
  c.ok(switched.switched === true, 'normal: switching inch -> mm succeeds');
  c.equal(field.unit, 'mm', 'normal: current unit is mm');
  c.equal(field.text, '25.4', 'normal: displayed value after switch is 25.4');
  c.equal(field.committedMm.toFractionString(), '127/5',
    'normal: internal standard value is 127/5 mm');
  c.ok(field.committedMm.equals(Rational.of(127n, 5n)), 'normal: rational equality 127/5');

  // --- the reusable DOM component performs the same sequence through real events ------
  {
    const mount = createMount(globalThis.document);
    const qi = new QuantityInput(mount, { unit: 'inch', decimals: 4, initialText: '1' });
    c.equal(qi.input.value, '1', 'normal/DOM: initial raw text is shown untouched');
    qi.select.value = 'mm';
    qi.select.emit('change');
    c.equal(qi.select.value, 'mm', 'normal/DOM: select reflects mm');
    c.equal(qi.input.value, '25.4', 'normal/DOM: input shows 25.4 after unit switch');
    c.equal(qi.field.committedMm.toFractionString(), '127/5', 'normal/DOM: exact mm state');
    c.ok(qi.valueRows.standard.textContent.includes('127/5'), 'normal/DOM: standard-value layer shows fraction');
    qi.destroy();
  }

  // --- commit/blur rounds the DISPLAY only; the exact canonical value is preserved -----
  const roundingField = new QuantityField({ unit: 'mm', decimals: 2 });
  roundingField.setText('1.234');
  const commit = roundingField.commit();
  c.ok(commit.ok === true, 'normal: commit of complete text succeeds');
  c.equal(roundingField.text, '1.23', 'normal: blur/commit rounds display 1.234 -> 1.23 (2 dp)');
  c.equal(roundingField.committedMm.toFractionString(), '617/500',
    'normal: canonical value stays the exact typed rational 1.234 = 617/500');
  const recommit = roundingField.commit();
  c.ok(recommit.unchanged === true, 'normal: re-committing the formatted echo is a no-op');
  c.equal(roundingField.committedMm.toFractionString(), '617/500',
    'normal: the rounded display is never folded back into the exact value');

  // Half-away-from-zero rounding is exercised on the core too.
  c.equal(Rational.of(1n, 2n).toFixed(0), '1', 'normal: +0.5 rounds away from zero to 1');
  c.equal(Rational.of(-1n, 2n).toFixed(0), '-1', 'normal: -0.5 rounds away from zero to -1');
  c.equal(Rational.of(2345n, 1000n).toFixed(2), '2.35', 'normal: exact 2.345 ties up to 2.35');

  // --- real Java validation service ---------------------------------------------------
  const java = javaBatch([
    { id: 'normal-validate', op: 'validate', text: '1', unit: 'inch', decimals: 4, version: 1 },
    { id: 'normal-convert', op: 'convert', mmNum: '127', mmDen: '5', unit: 'mm', decimals: 4 },
  ]);
  const validate = java['normal-validate'];
  c.equal(validate.status, 'complete', 'normal/Java: validate reports complete');
  c.equal(validate.code, 'OK', 'normal/Java: code OK');
  c.equal(validate.mm.num, '127', 'normal/Java: mm numerator 127');
  c.equal(validate.mm.den, '5', 'normal/Java: mm denominator 5');
  c.equal(validate.valueInUnit.num, '1', 'normal/Java: literal in inch is 1');
  const converted = java['normal-convert'];
  c.equal(converted.status, 'complete', 'normal/Java: convert complete');
  c.equal(converted.displayText, '25.4', 'normal/Java: inch->mm display is 25.4');
  c.equal(converted.valueInUnit.num, '127', 'normal/Java: converted numerator 127');
  c.equal(converted.valueInUnit.den, '5', 'normal/Java: converted denominator 5');
}

// ----------------------------------------------------------------- counterexample

async function runCounterexample(c) {
  // --- materials/cases.json counterexample: "1e-" + switch:cm -------------------------
  const field = new QuantityField({ unit: 'mm', decimals: 2 }); // case omits unit -> default mm
  const draft = field.setText('1e-');
  c.equal(draft.kind, 'draft', 'counterexample: "1e-" is a draft, not a number');
  c.equal(draft.code, 'EXPONENT_INCOMPLETE', 'counterexample: draft code EXPONENT_INCOMPLETE');
  c.ok(String(draft.message).includes('指数'), 'counterexample: reason explains the unfinished exponent');

  const blocked = field.switchUnit('cm');
  c.ok(blocked.switched === false && blocked.blocked === true, 'counterexample: switch to cm is blocked');
  c.equal(field.unit, 'mm', 'counterexample: original unit mm is retained');
  c.equal(field.text, '1e-', 'counterexample: draft text "1e-" is retained');
  c.equal(field.committedMm, null, 'counterexample: no committed standard value exists');
  c.equal(field.status.code, 'UNIT_SWITCH_BLOCKED', 'counterexample: status code UNIT_SWITCH_BLOCKED');
  c.ok(field.status.message.includes('cm'), 'counterexample: explanation names requested unit cm');
  c.ok(field.status.message.includes('指数'), 'counterexample: explanation states the exponent problem');

  const blockedAgain = field.switchUnit('inch');
  c.ok(blockedAgain.blocked === true, 'counterexample: any other unit switch is also blocked');
  c.equal(field.unit, 'mm', 'counterexample: unit still mm after second blocked attempt');

  // Completing the unfinished exponent recovers the draft and allows the switch.
  field.setText('1e-3');
  c.equal(field.parse.kind, 'complete', 'counterexample recovery: "1e-3" is complete');
  const recovered = field.switchUnit('cm');
  c.ok(recovered.switched === true, 'counterexample recovery: switch to cm now succeeds');
  c.equal(field.unit, 'cm', 'counterexample recovery: unit cm');
  c.equal(field.committedMm.toFractionString(), '1/1000',
    'counterexample recovery: 1e-3 mm is exactly 1/1000 mm');

  // --- the real DOM component enforces the same blocking through its change handler ----
  {
    const mount = createMount(globalThis.document);
    let callbackPayload = null;
    const qi = new QuantityInput(mount, {
      unit: 'mm', decimals: 2, initialText: '1e-',
      onUnitBlocked: (p) => { callbackPayload = p; },
    });
    c.equal(qi.input.value, '1e-', 'counterexample/DOM: draft rendered');
    qi.input.value = '1e-';
    qi.input.emit('input');
    c.equal(qi.input.value, '1e-', 'counterexample/DOM: input event never reformats the draft');
    qi.select.value = 'cm';
    qi.select.emit('change');
    c.equal(qi.select.value, 'mm', 'counterexample/DOM: select visually reverts to mm');
    c.equal(qi.field.unit, 'mm', 'counterexample/DOM: field keeps mm');
    c.equal(qi.input.value, '1e-', 'counterexample/DOM: text box keeps "1e-"');
    c.ok(qi.statusEl.className.includes('qi-status--blocked'), 'counterexample/DOM: blocked status class');
    c.ok(qi.statusEl.textContent.includes('指数') && qi.statusEl.textContent.includes('cm'),
      'counterexample/DOM: visible explanation includes reason and target unit');
    c.ok(callbackPayload && callbackPayload.code === 'EXPONENT_INCOMPLETE',
      'counterexample/DOM: onUnitBlocked callback carries the reason');
    qi.destroy();
  }

  // --- full draft / invalid grammar matrix on the real JS core -------------------------
  const drafts = ['', '-', '+', '.', '-.', '1.', '-12.', '1e', '1E', '1e+', '1e-', '1E-', '1.e'];
  for (const text of drafts) {
    c.equal(classifyInput(text).kind, 'draft', `JS draft fragment ${JSON.stringify(text)} stays draft`);
  }
  const invalid = ['abc', '1.2.3', '12a', '--1', '1e++2', '1e2.3', 'NaN', 'Infinity', '0x10',
    '1e19', '1e-19', '1234567890123456789012345678901'];
  for (const text of invalid) {
    c.equal(classifyInput(text).kind, 'invalid', `JS malformed/over-limit ${JSON.stringify(text)} is invalid`);
  }

  // --- the real Java service classifies the same inputs and marks stale versions -------
  const requests = [
    { id: 'ce-java', op: 'validate', text: '1e-', unit: 'cm' },
    ...drafts.map((text, i) => ({ id: `js-draft-${i}`, op: 'validate', text, unit: 'mm' })),
    ...invalid.map((text, i) => ({ id: `js-invalid-${i}`, op: 'validate', text, unit: 'mm' })),
    { id: 'ver-v5', op: 'validate', text: '5', unit: 'mm', version: 5, session: 'check-session' },
    { id: 'ver-v4', op: 'validate', text: '4', unit: 'mm', version: 4, session: 'check-session' },
  ];
  const java = javaBatch(requests);
  const ce = java['ce-java'];
  c.equal(ce.status, 'draft', 'counterexample/Java: "1e-" is draft');
  c.equal(ce.code, 'EXPONENT_INCOMPLETE', 'counterexample/Java: code matches JS');
  c.ok(String(ce.message).includes('指数'), 'counterexample/Java: Chinese explanation');
  c.ok(!('mm' in ce), 'counterexample/Java: draft response contains no mm value');
  drafts.forEach((text, i) => {
    c.equal(java[`js-draft-${i}`].status, 'draft', `Java draft ${JSON.stringify(text)}`);
  });
  invalid.forEach((text, i) => {
    c.equal(java[`js-invalid-${i}`].status, 'invalid', `Java invalid ${JSON.stringify(text)}`);
  });
  c.equal(java['ver-v5'].stale, false, 'version guard: v5 is current');
  c.equal(java['ver-v4'].stale, true, 'version guard: late v4 after v5 is flagged stale');

  // --- client-side version gate: an old response resolving late must not overwrite ----
  let resolveOld;
  const oldResponse = new Promise((resolve) => { resolveOld = resolve; });
  let validatorCalls = 0;
  const gated = new QuantityField({ unit: 'mm', decimals: 2 });
  const validator = async (payload) => {
    validatorCalls += 1;
    if (payload.version === 1) return oldResponse; // v1 deliberately hangs until v2 is applied
    return { version: payload.version, status: 'complete', code: 'OK', mm: { num: '2', den: '1' }, displayText: '2' };
  };
  gated.setText('1');
  const p1 = gated.requestValidation(validator);
  gated.setText('2');
  const p2 = gated.requestValidation(validator);
  const r2 = await p2;
  c.ok(r2.applied === true && r2.stale === false, 'version gate: newest v2 response applied');
  c.equal(gated.appliedServerVersion, 2, 'version gate: applied version is 2');
  c.equal(gated.serverState.mm.num, '2', 'version gate: panel holds the new v2 value');
  resolveOld({ version: 1, status: 'complete', code: 'OK', mm: { num: '1', den: '1' }, displayText: '1' });
  const r1 = await p1;
  c.ok(r1.applied === false && r1.stale === true, 'version gate: late old v1 result rejected');
  c.equal(gated.appliedServerVersion, 2, 'version gate: old validation did not change applied version');
  c.equal(gated.serverState.mm.num, '2', 'version gate: old validation did not overwrite the new value');
  c.equal(validatorCalls, 2, 'version gate: exactly two validation requests were issued');
}

// ------------------------------------------------------------------- recovery

async function runRecovery(c) {
  // --- materials/cases.json recovery: exact standard value 1/3 mm, three unit switches ---
  const field = new QuantityField({ unit: 'mm', decimals: 2 });
  field.setCommittedMm(1n, 3n);
  c.equal(field.committedMm.toFractionString(), '1/3', 'recovery: seeded canonical value is 1/3 mm');
  c.equal(field.text, '0.33', 'recovery: initial mm display rounded to 0.33');

  const steps = [
    { unit: 'cm', text: '0.03', num: '1', den: '30' },
    { unit: 'inch', text: '0.01', num: '5', den: '381' },
    { unit: 'mm', text: '0.33', num: '1', den: '3' },
  ];
  for (const step of steps) {
    const result = field.switchUnit(step.unit);
    c.ok(result.switched === true, `recovery: switch to ${step.unit} succeeds`);
    c.equal(field.unit, step.unit, `recovery: current unit ${step.unit}`);
    c.equal(field.text, step.text,
      `recovery: display in ${step.unit} is ${step.text} (rounded from the exact rational)`);
    c.equal(field.committedMm.toFractionString(), '1/3',
      `recovery: canonical mm stays 1/3 after switching to ${step.unit}`);
    c.equal(fromMillimetres(field.committedMm, step.unit).toFractionString(),
      `${step.num}/${step.den}`, `recovery: exact value in ${step.unit} is ${step.num}/${step.den}`);
  }

  // The reusable DOM component shows the same preservation across the switch sequence.
  {
    const mount = createMount(globalThis.document);
    const qi = new QuantityInput(mount, { unit: 'mm', decimals: 2, initialMm: { num: '1', den: '3' } });
    c.equal(qi.input.value, '0.33', 'recovery/DOM: initial display 0.33');
    for (const [unit, text] of [['cm', '0.03'], ['inch', '0.01'], ['mm', '0.33']]) {
      const r = qi.switchUnit(unit);
      c.ok(r.switched, `recovery/DOM: switch ${unit}`);
      c.equal(qi.input.value, text, `recovery/DOM: ${unit} display ${text}`);
      c.equal(qi.field.committedMm.toFractionString(), '1/3', `recovery/DOM: exact value preserved at ${unit}`);
    }
    qi.destroy();
  }

  // Finer precision still derives every display from the exact 1/3, never from a prior echo.
  const fine = new QuantityField({ unit: 'mm', decimals: 4 });
  fine.setCommittedMm(1n, 3n);
  fine.switchUnit('cm');
  c.equal(fine.text, '0.0333', 'recovery 4dp: 1/3 mm in cm rounds to 0.0333');
  fine.switchUnit('inch');
  c.equal(fine.text, '0.0131', 'recovery 4dp: 5/381 inch rounds to 0.0131');
  fine.switchUnit('mm');
  c.equal(fine.text, '0.3333', 'recovery 4dp: back to mm shows 0.3333');
  c.equal(fine.committedMm.toFractionString(), '1/3', 'recovery 4dp: canonical still 1/3');

  // --- the real Java service runs the identical recovery conversion sequence ----------
  const java = javaBatch(steps.map((s, i) => ({
    id: `recovery-java-${s.unit}`, op: 'convert', mmNum: '1', mmDen: '3',
    unit: s.unit, decimals: 2, version: i + 1, session: 'recovery-session',
  })));
  for (const step of steps) {
    const r = java[`recovery-java-${step.unit}`];
    c.equal(r.status, 'complete', `recovery/Java: convert to ${step.unit} complete`);
    c.equal(r.mm.num, '1', `recovery/Java: mm numerator stays 1 (${step.unit})`);
    c.equal(r.mm.den, '3', `recovery/Java: mm denominator stays 3 (${step.unit})`);
    c.equal(r.valueInUnit.num, step.num, `recovery/Java: ${step.unit} exact numerator`);
    c.equal(r.valueInUnit.den, step.den, `recovery/Java: ${step.unit} exact denominator`);
    c.equal(r.displayText, step.text, `recovery/Java: rounded display ${step.text}`);
  }

  // --- cross-implementation equivalence: JS core vs Java service on a number corpus ----
  const corpus = [
    { text: '1', unit: 'mm', expected: '1' },
    { text: '25.4', unit: 'mm', expected: '127/5' },
    { text: '1e-3', unit: 'mm', expected: '1/1000' },
    { text: '1.5e2', unit: 'mm', expected: '150' },
    { text: '-0.0001', unit: 'mm', expected: '-1/10000' },
    { text: '-1.2e-18', unit: 'mm', expected: '-3/2500000000000000000' },
    { text: '123456789012345678901234567890', unit: 'mm', expected: '123456789012345678901234567890' },
    { text: '1', unit: 'inch', expected: '127/5' },
    { text: '2.54', unit: 'cm', expected: '127/5' },
    { text: '0.01', unit: 'cm', expected: '1/10' },
    { text: '1e-2', unit: 'inch', expected: '127/500' },
  ];
  const WIDE_MIN = { num: '-1000000000000000000000000000000', den: '1' }; // -1e30 mm
  const WIDE_MAX = { num: '1000000000000000000000000000000', den: '1' }; // +1e30 mm
  const corpusJava = javaBatch(corpus.map((item, i) => ({
    id: `corpus-${i}`, op: 'validate', text: item.text, unit: item.unit, decimals: 6,
    minMm: WIDE_MIN, maxMm: WIDE_MAX,
  })));
  corpus.forEach((item, i) => {
    const parsed = classifyInput(item.text);
    c.equal(parsed.kind, 'complete', `corpus: ${item.text} ${item.unit} parses`);
    const jsMm = toMillimetres(parsed.value, item.unit);
    c.equal(jsMm.toFractionString(), item.expected,
      `corpus JS exact mm for ${item.text} ${item.unit}`);
    const jr = corpusJava[`corpus-${i}`];
    c.equal(jr.status, 'complete', `corpus Java complete for ${item.text} ${item.unit}`);
    const javaFrac = jr.mm.den === '1' ? jr.mm.num : `${jr.mm.num}/${jr.mm.den}`;
    c.equal(javaFrac, item.expected,
      `corpus Java exact mm for ${item.text} ${item.unit} matches hand expectation`);
    c.equal(javaFrac, jsMm.toFractionString(),
      `corpus JS and Java agree on ${item.text} ${item.unit}`);
  });

  // --- server constraints are compared as exact rationals, plus the length constraint ----
  const constraintJava = javaBatch([
    { id: 'c-boundary', op: 'validate', text: '1e5', unit: 'mm', decimals: 2,
      minMm: { num: '0', den: '1' }, maxMm: { num: '100000', den: '1' } },
    { id: 'c-over', op: 'validate', text: '100000.0001', unit: 'mm', decimals: 2,
      minMm: { num: '0', den: '1' }, maxMm: { num: '100000', den: '1' } },
    { id: 'c-under', op: 'validate', text: '-1', unit: 'mm',
      minMm: { num: '0', den: '1' }, maxMm: { num: '1000000', den: '1' } },
    { id: 'c-inch-boundary', op: 'validate', text: '1', unit: 'inch',
      minMm: { num: '0', den: '1' }, maxMm: { num: '127', den: '5' } },
    { id: 'c-too-long', op: 'validate', text: '1'.repeat(90), unit: 'mm', maxTextLength: 80 },
  ]);
  c.equal(constraintJava['c-boundary'].status, 'complete', 'constraints: 1e5 mm equals the max boundary exactly');
  c.equal(constraintJava['c-over'].code, 'ABOVE_MAX', 'constraints: 100000.0001 compared exactly and rejected');
  c.equal(constraintJava['c-under'].code, 'BELOW_MIN', 'constraints: negative value below min 0 rejected');
  c.equal(constraintJava['c-inch-boundary'].status, 'complete',
    'constraints: 1 inch == maxMm 127/5 boundary accepted by rational comparison');
  c.equal(constraintJava['c-too-long'].code, 'TEXT_TOO_LONG', 'constraints: server max text length enforced');
  c.ok(String(constraintJava['c-over'].message).includes('有理数'),
    'constraints: rejection message notes exact rational comparison');
}

export const checks = [
  { name: 'normal', run: runNormal },
  { name: 'counterexample', run: runCounterexample },
  { name: 'recovery', run: runRecovery },
];
