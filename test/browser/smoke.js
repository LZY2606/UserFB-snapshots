// smoke.js — in-page real-browser scenario used by test/browser-smoke.mjs (CDP/Chrome).
// It imports the REAL reusable component and exercises real DOM events plus the browser
// editing stack (selection replacement and undo via document.execCommand).
import { QuantityInput } from '../../src/js/quantity-input.js';

const results = [];
let failures = 0;

function check(cond, msg) {
  results.push({ ok: !!cond, msg });
  if (!cond) failures += 1;
}
function eq(actual, expected, msg) {
  check(actual === expected, `${msg} | expected=${JSON.stringify(expected)} actual=${JSON.stringify(actual)}`);
}

function publish() {
  const summary = { failures, total: results.length, results };
  window.__SMOKE_RESULT__ = summary;
  const pre = document.getElementById('results');
  pre.textContent = results.map((r) => `${r.ok ? 'PASS' : 'FAIL'}  ${r.msg}`).join('\n')
    + `\n\n${failures === 0 ? 'BROWSER_SMOKE_OK' : 'BROWSER_SMOKE_FAIL'} total=${results.length} failures=${failures}`;
  document.title = failures === 0 ? 'BROWSER_SMOKE_OK' : 'BROWSER_SMOKE_FAIL';
}

try {
  // ------------------------------------------------- normal case: 1 inch -> mm
  const normal = new QuantityInput(document.getElementById('cases'), {
    label: 'normal', unit: 'inch', decimals: 4, initialText: '1',
  });
  eq(normal.input.value, '1', 'normal: raw initial text');
  normal.select.value = 'mm';
  normal.select.dispatchEvent(new Event('change', { bubbles: true }));
  eq(normal.select.value, 'mm', 'normal: select is mm');
  eq(normal.input.value, '25.4', 'normal: display 25.4 after switch');
  eq(normal.field.committedMm.toFractionString(), '127/5', 'normal: exact 127/5 mm');
  check(normal.valueRows.standard.textContent.includes('127/5'), 'normal: standard layer rendered');

  // --------------------------------------- counterexample: 1e- switch blocked
  const counter = new QuantityInput(document.getElementById('cases'), {
    label: 'counterexample', unit: 'mm', decimals: 2, initialText: '1e-',
  });
  eq(counter.input.value, '1e-', 'counter: draft shown');
  counter.select.value = 'cm';
  counter.select.dispatchEvent(new Event('change', { bubbles: true }));
  eq(counter.select.value, 'mm', 'counter: select reverted to mm');
  eq(counter.field.unit, 'mm', 'counter: unit retained');
  eq(counter.input.value, '1e-', 'counter: draft text retained');
  check(counter.statusEl.className.includes('qi-status--blocked'), 'counter: blocked status class');
  check(counter.statusEl.textContent.includes('指数'), 'counter: explanation mentions exponent');

  // ----------------------------------------------------- recovery: 1/3 mm tour
  const recovery = new QuantityInput(document.getElementById('cases'), {
    label: 'recovery', unit: 'mm', decimals: 2, initialMm: { num: '1', den: '3' },
  });
  eq(recovery.input.value, '0.33', 'recovery: initial 0.33');
  for (const [unit, text] of [['cm', '0.03'], ['inch', '0.01'], ['mm', '0.33']]) {
    recovery.switchUnit(unit);
    eq(recovery.input.value, text, `recovery: ${unit} display ${text}`);
    eq(recovery.field.committedMm.toFractionString(), '1/3', `recovery: exact stays 1/3 at ${unit}`);
  }

  // --------------------------- editing lab: selection replace + native undo
  const lab = new QuantityInput(document.getElementById('editing-lab'), {
    label: '编辑实验室', unit: 'mm', decimals: 2,
  });
  const input = lab.input;
  window.__labInput = input;
  window.__lab = lab;

  input.focus();
  input.value = '1234';
  input.dispatchEvent(new Event('input', { bubbles: true }));
  input.setSelectionRange(1, 3); // select "23"
  const replaced = document.execCommand('insertText', false, '9');
  check(replaced, 'execCommand insertText executed');
  eq(input.value, '194', 'selected text replacement yields 194 (component never clobbers value)');
  input.dispatchEvent(new Event('input', { bubbles: true }));

  const undone = document.execCommand('undo');
  check(undone, 'execCommand undo executed');
  eq(input.value, '1234', 'native undo restores pre-replacement text');

  // Paste-style insertion over a selection (same editing path as Ctrl+V insertion).
  input.focus();
  input.setSelectionRange(0, input.value.length);
  document.execCommand('insertText', false, '1.234');
  eq(input.value, '1.234', 'inserted text replaces selection');
  input.dispatchEvent(new Event('input', { bubbles: true }));

  // Blur commits and rounds the display to 2 decimals; exact state stays precise.
  input.dispatchEvent(new FocusEvent('blur', { bubbles: false }));
  await new Promise((resolve) => setTimeout(resolve, 60));
  eq(input.value, '1.23', 'blur rounds display to 1.23');
  eq(lab.field.committedMm.toFractionString(), '617/500', 'blur keeps exact 1.234 = 617/500');

  // Typing a draft afterwards must not be reformatted by the component.
  input.focus();
  input.value = '1e-';
  input.dispatchEvent(new Event('input', { bubbles: true }));
  eq(input.value, '1e-', 'draft typing preserved in real browser');
  check(lab.statusEl.className.includes('qi-status--draft'), 'draft status shown in browser');
} catch (err) {
  failures += 1;
  results.push({ ok: false, msg: 'EXCEPTION: ' + (err?.stack || err) });
}

publish();
