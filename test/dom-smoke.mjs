// dom-smoke.mjs — drives the REAL QuantityInput component class with the minimal DOM shim
// (test/dom-shim.mjs) to verify event wiring, blocked unit switching, blur formatting and
// the three-layer readouts. Run: node test/dom-smoke.mjs
// Real-browser behavior (native selection replacement / paste / undo / caret) is exercised by
// test/browser-smoke.mjs and the manual steps in README.md.
import { installMiniDom, createMount } from './dom-shim.mjs';
import { QuantityInput } from '../src/js/quantity-input.js';

installMiniDom();

let assertions = 0;
function check(cond, msg) {
  assertions++;
  if (!cond) throw new Error('DOM_SMOKE_FAIL: ' + msg);
}
function eq(actual, expected, msg) {
  assertions++;
  if (actual !== expected) throw new Error(`DOM_SMOKE_FAIL: ${msg} | expected=<${expected}> actual=<${actual}>`);
}

// ---------------------------------------------------------- normal case via DOM
{
  const document = globalThis.document;
  const mount = createMount(document);
  const qi = new QuantityInput(mount, { label: 'L', unit: 'inch', decimals: 4, initialText: '1' });
  check(qi.input.value === '1', 'initial text rendered into input');
  check(qi.field.liveMm.toFractionString() === '127/5', 'live exact mm 127/5');

  // Simulate the user choosing mm in the native select.
  qi.select.value = 'mm';
  qi.select.emit('change');
  eq(qi.select.value, 'mm', 'select stays mm after switch');
  eq(qi.input.value, '25.4', 'input shows converted display 25.4');
  eq(qi.field.committedMm.toFractionString(), '127/5', 'canonical exact value');
  check(qi.statusEl.className.includes('qi-status--unit'), 'status uses unit variant');
  check(qi.valueRows.standard.textContent.includes('127/5'), 'standard readout shows fraction');
  check(qi.valueRows.unit.textContent.includes('inch') === false, 'unit readout now mm');
  qi.destroy();
  check(mount.children.length === 0, 'destroy removes root');
}

// ------------------------------------------------- counterexample via real events
{
  const document = globalThis.document;
  const mount = createMount(document);
  let blockedPayload = null;
  const qi = new QuantityInput(mount, {
    unit: 'mm', decimals: 2, initialText: '1e-',
    onUnitBlocked: (p) => { blockedPayload = p; },
  });
  eq(qi.input.value, '1e-', 'draft initial text shown');
  check(qi.statusEl.className.includes('qi-status--draft'), 'draft status styling');

  // A fresh input event (as the browser emits after each keystroke) must not rewrite the value.
  qi.input.value = '1e-';
  qi.input.emit('input');
  eq(qi.input.value, '1e-', 'input handler never reformats raw draft');

  // User picks cm: the change handler must block and revert the select.
  qi.select.value = 'cm';
  qi.select.emit('change');
  eq(qi.select.value, 'mm', 'select reverted to original unit mm');
  eq(qi.field.unit, 'mm', 'field unit kept mm');
  eq(qi.input.value, '1e-', 'draft text untouched');
  eq(qi.field.committedMm, null, 'no committed value');
  check(qi.statusEl.className.includes('qi-status--blocked'), 'blocked status styling');
  check(qi.statusEl.textContent.includes('指数'), 'explanation mentions exponent');
  check(qi.statusEl.textContent.includes('cm'), 'explanation names requested unit');
  check(blockedPayload && blockedPayload.code === 'EXPONENT_INCOMPLETE', 'onUnitBlocked callback payload');

  // Typing the missing exponent digits recovers the draft, then switching works.
  qi.input.value = '1e-3';
  qi.input.emit('input');
  eq(qi.field.parse.kind, 'complete', 'completed exponent parses');
  qi.select.value = 'cm';
  qi.select.emit('change');
  eq(qi.field.unit, 'cm', 'switch allowed after completion');
  eq(qi.field.committedMm.toFractionString(), '1/1000', '1e-3 mm exact');
  qi.destroy();
}

// ------------------------------------------- blur/commit rounding without feedback
{
  const document = globalThis.document;
  const mount = createMount(document);
  const qi = new QuantityInput(mount, { unit: 'mm', decimals: 2 });
  // Simulate typing "1.234" with a partial selection replacement already handled natively.
  qi.input.value = '1.234';
  qi.input.setSelectionRange(5, 5);
  qi.input.emit('input');
  eq(qi.input.value, '1.234', 'typing is not reformatted live');
  const result = await qi.submit('blur');
  check(result.ok, 'blur commit ok');
  eq(qi.input.value, '1.23', 'blur rounds display to 2 dp');
  eq(qi.field.committedMm.toFractionString(), '617/500', 'canonical keeps exact typed rational');
  // Native blur event wiring must not throw and must stay idempotent.
  qi.input.emit('blur');
  eq(qi.input.value, '1.23', 'second blur keeps formatted echo');
  eq(qi.field.committedMm.toFractionString(), '617/500', 'no re-parse of rounded display');
  qi.destroy();
}

// ------------------------------------------------------------- recovery 1/3 mm
{
  const document = globalThis.document;
  const mount = createMount(document);
  const qi = new QuantityInput(mount, { unit: 'mm', decimals: 2, initialMm: { num: '1', den: '3' } });
  eq(qi.input.value, '0.33', 'recovery seed display mm');
  eq(qi.valueRows.standard.textContent, '1/3 mm', 'standard layer shows 1/3 mm');
  for (const [unit, text] of [['cm', '0.03'], ['inch', '0.01'], ['mm', '0.33']]) {
    const r = qi.switchUnit(unit);
    check(r.switched, `switch ${unit}`);
    eq(qi.input.value, text, `recovery display ${unit}=${text}`);
    eq(qi.field.committedMm.toFractionString(), '1/3', `canonical unchanged after ${unit}`);
  }
  qi.destroy();
}

// ------------------------------------------------- server constraints + gate wiring
{
  const document = globalThis.document;
  const mount = createMount(document);
  let received = [];
  const payloads = [];
  const qi = new QuantityInput(mount, {
    unit: 'mm', decimals: 2, initialText: '1',
    validator: async (payload) => {
      payloads.push(payload);
      return {
        version: payload.version, status: 'complete', code: 'OK',
        mm: { num: '1', den: '1' }, displayText: '1',
      };
    },
    onServerResult: (state) => received.push(state.version),
  });
  qi.applyServerConstraints({ maxTextLength: 12 });
  eq(qi.input.getAttribute('maxlength'), '12', 'server maxTextLength applied to input');
  eq(qi.field.maxTextLength, 12, 'field stores maxTextLength');
  const out = await qi.submit('button');
  check(out.server && out.server.applied, 'component runs versioned validator and applies');
  check(received.includes(1), 'onServerResult callback fired');
  // A fresh edit must send the RAW typed text (not the rounded echo) to the server.
  qi.setText('1.234');
  eq(qi.input.value, '1.234', 'raw edit visible before commit');
  const out2 = await qi.submit('blur');
  check(out2.ok && !out2.unchanged, 'fresh edit commit');
  eq(qi.input.value, '1.23', 'display rounded after commit');
  eq(payloads[1].text, '1.234', 'validator receives raw text 1.234, not rounded 1.23');
  eq(payloads[1].unit, 'mm', 'validator payload carries unit');
  // Immediate second submit (blur/button double event) is a no-op echo and issues no request.
  const before = payloads.length;
  await qi.submit('button');
  eq(payloads.length, before, 'echo re-submit does not issue another validation');
  qi.destroy();
}

console.log(`DOM_SMOKE_OK assertions=${assertions}`);
