// demo-smoke.mjs — loads the REAL src/web/settings-demo.js page glue under the mini DOM and
// verifies all five QuantityInput instances mount, the save payload collects exact mm
// rationals, and the offline-server path degrades gracefully (no fetch in Node).
// Run: node test/demo-smoke.mjs
import { installMiniDom } from './dom-shim.mjs';

const document = installMiniDom();
globalThis.window = globalThis;

for (const id of [
  'server-log', 'last-response', 'constraints', 'save-json', 'chk-lag',
  'btn-save', 'btn-clear-log', 'btn-reconfig',
  'mount-rail', 'mount-hole', 'mount-case-normal', 'mount-case-counter', 'mount-case-recovery',
]) {
  document.getElementById(id);
}

let assertions = 0;
function check(cond, msg) {
  assertions++;
  if (!cond) throw new Error('DEMO_SMOKE_FAIL: ' + msg);
}
function eq(actual, expected, msg) {
  assertions++;
  if (actual !== expected) throw new Error(`DEMO_SMOKE_FAIL: ${msg} | expected=<${expected}> actual=<${actual}>`);
}

await import('../src/web/settings-demo.js');

const demo = globalThis.__quantityDemo;
check(!!demo, 'settings-demo exposes window.__quantityDemo');
for (const key of ['rail', 'hole', 'caseNormal', 'caseCounter', 'caseRecovery']) {
  check(!!demo[key] && typeof demo[key].switchUnit === 'function', `demo component ${key} mounted`);
}

// Initial state of the seeded components.
eq(demo.rail.getState().committedMm, '1250', 'rail seeded with 1250 mm exact');
eq(demo.caseNormal.getState().unit, 'inch', 'normal case starts in inch');
eq(demo.caseNormal.input.value, '1', 'normal case shows raw "1"');
eq(demo.caseCounter.input.value, '1e-', 'counterexample shows draft "1e-"');
eq(demo.caseRecovery.input.value, '0.33', 'recovery seeded display 0.33');
eq(demo.caseRecovery.getState().committedMm, '1/3', 'recovery exact 1/3 mm');

// Drive the normal case through its real public switch API (same handler as the select).
const normalResult = demo.caseNormal.switchUnit('mm');
check(normalResult.switched, 'normal case switch succeeds');
eq(demo.caseNormal.input.value, '25.4', 'normal case renders 25.4 after switch');

// Counterexample switch must be blocked at the page-mounted component too.
const blocked = demo.caseCounter.switchUnit('cm');
check(blocked.blocked && !blocked.switched, 'counterexample blocked at page component');
eq(demo.caseCounter.getState().unit, 'mm', 'counterexample unit retained');

// Recovery sequence on the page-mounted case.
for (const [unit, text] of [['cm', '0.03'], ['inch', '0.01'], ['mm', '0.33']]) {
  demo.caseRecovery.switchUnit(unit);
  eq(demo.caseRecovery.input.value, text, `recovery page display ${unit}=${text}`);
  eq(demo.caseRecovery.getState().committedMm, '1/3', `recovery page exact preserved ${unit}`);
}

// Click the page "save" button. Server fetch is unavailable in Node; allSettled absorbs that,
// and the payload must still be built from the exact committed rationals.
document.getElementById('btn-save').emit('click');
await new Promise((resolve) => setTimeout(resolve, 80));
const saveJson = document.getElementById('save-json').textContent;
check(saveJson.includes('"railLengthMm"'), 'save payload contains railLengthMm');
check(saveJson.includes('"num": "1250"'), 'save payload has exact rail numerator 1250');
check(saveJson.includes('"den": "1"'), 'save payload denominator 1');

// The config load attempted fetch and should have rendered the offline chip.
const constraintsText = document.getElementById('constraints').textContent;
check(constraintsText.includes('服务离线') || constraintsText.includes('maxTextLength'),
  'constraints panel renders offline fallback or config');

console.log(`DEMO_SMOKE_OK assertions=${assertions}`);
