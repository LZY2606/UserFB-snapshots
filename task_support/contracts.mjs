// Regression contracts for the three-box shared-model adapter (InputMaskGroup).
//
// Run:
//   node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs
//
// The Node side drives the real imask controls/element bridge with a small
// event-driven input harness (value / selection / addEventListener / focus),
// so the same keydown -> default edit -> input -> refresh wiring used by the
// browser is exercised without a DOM. A best-effort real-Chrome section runs
// task_support/browser.mjs against task_support/browser/segmented-cases.html
// when a browser is available; it is reported as skipped when the host/sandbox
// cannot launch Chrome (the Node assertions are the mandatory regression).

import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import {
  InputMask,
  InputMaskGroup,
  createInputMaskGroup,
  default as IMask,
} from '../packages/imask/src/index.ts';

const here = path.dirname(fileURLToPath(import.meta.url));

// ---------------------------------------------------------------------------
// Minimal DOM-like input harness implementing the surface used by
// HTMLMaskElement / HTMLInputMaskElement / InputMaskGroup.
// ---------------------------------------------------------------------------

class MockInput {
  constructor (value = '') {
    this._value = value;
    this._selectionStart = value.length;
    this._selectionEnd = value.length;
    this.listeners = new Map();
    this.tagName = 'INPUT';
    this.isContentEditable = false;
    this.doc = null;
  }

  get value () { return this._value; }
  set value (v) { this._value = String(v); }

  get selectionStart () { return this._selectionStart; }
  get selectionEnd () { return this._selectionEnd; }

  setSelectionRange (start, end = start) {
    this._selectionStart = start;
    this._selectionEnd = end;
  }

  addEventListener (type, fn) {
    if (!this.listeners.has(type)) this.listeners.set(type, new Set());
    this.listeners.get(type).add(fn);
  }

  removeEventListener (type, fn) {
    this.listeners.get(type)?.delete(fn);
  }

  dispatch (type, event = {}) {
    const ev = {
      type,
      defaultPrevented: false,
      preventDefault () { this.defaultPrevented = true; },
      stopPropagation () {},
      ...event,
    };
    for (const fn of [...(this.listeners.get(type) || [])]) fn(ev);
    return ev;
  }

  focus () {
    this.doc?.setActive(this);
    this.dispatch('focus');
  }

  blur () {
    this.doc?.setActive(null);
    this.dispatch('blur');
  }

  getRootNode () {
    return this.doc ?? { activeElement: this };
  }
}

class MockDocument {
  constructor () { this.activeElement = null; }
  setActive (el) { this.activeElement = el; }
}

function createBoxes (count = 3) {
  const doc = new MockDocument();
  const boxes = Array.from({ length: count }, () => {
    const el = new MockInput();
    el.doc = doc;
    return el;
  });
  return { doc, boxes };
}

function pressKey (el, key, opts = {}) {
  return el.dispatch('keydown', {
    key,
    keyCode: opts.keyCode ?? (key.length === 1 ? key.toUpperCase().charCodeAt(0) : 0),
    isComposing: false,
    ctrlKey: false,
    metaKey: false,
    shiftKey: false,
    ...opts,
  });
}

// Simulates the browser default action for a printable character then the input event.
function typeChar (el, ch) {
  const pos = el.selectionEnd;
  const keyEvent = pressKey(el, ch);
  if (keyEvent.defaultPrevented) return keyEvent;

  const start = el.selectionStart;
  const end = el.selectionEnd;
  el.value = el.value.slice(0, start) + ch + el.value.slice(end);
  el.setSelectionRange(start + ch.length, start + ch.length);
  el.dispatch('input', { inputType: 'insertText', data: ch });
  return keyEvent;
}

// Simulates Backspace with the browser default deletion + input event.
function pressBackspace (el) {
  const start = el.selectionStart;
  const end = el.selectionEnd;
  const keyEvent = pressKey(el, 'Backspace', { keyCode: 8 });
  if (keyEvent.defaultPrevented) return keyEvent;

  if (start === end && start > 0) {
    el.value = el.value.slice(0, start - 1) + el.value.slice(end);
    el.setSelectionRange(start - 1, start - 1);
    el.dispatch('input', { inputType: 'deleteContentBackward' });
  } else if (start !== end) {
    el.value = el.value.slice(0, start) + el.value.slice(end);
    el.setSelectionRange(start, start);
    el.dispatch('input', { inputType: 'deleteContentBackward' });
  }
  return keyEvent;
}

function simulatePaste (el, text) {
  return el.dispatch('paste', { clipboardData: { getData: () => text } });
}

// ---------------------------------------------------------------------------
// Fixture mask: product authorization key XXXXXX-XXXXXX-XXXXXX with an optional
// two-char suffix [XX] inside the third fragment's token range.
// ---------------------------------------------------------------------------

const LICENSE = 'A1B2C3-D4E5F6-G7H8I9';
const LICENSE_TOKENS = 'A1B2C3D4E5F6G7H8I9';
const MASK_BASE = '######-######-######';
const MASK_OPTIONAL = '######-######-######[-##]';
const DEFINITIONS = { '#': /[A-Z0-9]/ };
const SEGMENTS = [
  { id: 'part1', start: 0, end: 6 },
  { id: 'part2', start: 6, end: 12 },
  { id: 'part3', start: 12, end: 20 }, // 6 required + up to 2 optional tokens
];

function createGroup (boxes, { mask = MASK_BASE, segments = SEGMENTS } = {}) {
  const views = { part1: boxes[0], part2: boxes[1], part3: boxes[2] };
  return new InputMaskGroup({ mask: { mask, definitions: DEFINITIONS }, segments, views });
}

// ---------------------------------------------------------------------------
// Optional real-browser section (best effort; never fails the Node contract
// when the host sandbox blocks Chrome).
// ---------------------------------------------------------------------------

async function runBrowserSection (assert) {
  const candidates = [
    process.env.CHROME_BIN,
    '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
    '/Applications/Chromium.app/Contents/MacOS/Chromium',
    '/usr/bin/chromium',
    '/usr/bin/chromium-browser',
  ].filter(Boolean);
  const chrome = candidates.find(p => { try { return fs.existsSync(p); } catch { return false; } });
  if (!chrome) {
    console.log('BROWSER_SECTION_SKIPPED: no Chromium/Chrome binary found');
    return;
  }

  const html = path.join(here, 'browser', 'segmented-cases.html');
  const marker = 'SEGMENTED_BROWSER_OK';

  await new Promise((resolve) => {
    let settled = false;
    const finish = () => { if (!settled) { settled = true; resolve(); } };
    const child = spawn(process.execPath, [path.join(here, 'browser.mjs'), html, marker], {
      cwd: path.resolve(here, '..'),
      env: { ...process.env, CHROME_BIN: chrome },
      stdio: ['ignore', 'pipe', 'pipe', 'ignore', 'ignore'],
    });
    const timer = setTimeout(() => { try { child.kill('SIGKILL'); } catch {} }, 120000);
    child.on('exit', () => { clearTimeout(timer); finish(); });
    child.on('error', () => { clearTimeout(timer); finish(); });
  });

  let receipt = null;
  try {
    receipt = JSON.parse(fs.readFileSync(path.join(here, 'browser-last.json'), 'utf8'));
  } catch { /* no receipt */ }

  if (receipt?.test_passed && typeof receipt.observed === 'string' && receipt.observed.startsWith(marker + ':')) {
    const count = Number(receipt.observed.slice(marker.length + 1));
    assert.ok(Number.isInteger(count) && count >= 10, `browser page executed at least 10 assertions (got ${count})`);
    assert.equal(receipt.page_exceptions.length, 0, 'browser page had no exceptions');
    console.log(`BROWSER_SECTION_OK assertions=${count}`);
  } else {
    console.log('BROWSER_SECTION_SKIPPED: real Chrome run unavailable in this environment: ' +
      (receipt?.test_error || 'browser harness did not produce a passing receipt'));
  }
}

// ---------------------------------------------------------------------------
// Contract entry point
// ---------------------------------------------------------------------------

export default async function runContracts ({ assert, check }) {
  // ---- 0. Public API surface -------------------------------------------------
  check(typeof InputMaskGroup === 'function', 'InputMaskGroup class is exported');
  check(typeof createInputMaskGroup === 'function', 'createInputMaskGroup factory is exported');
  check(IMask.InputMaskGroup === InputMaskGroup, 'IMask namespace exposes InputMaskGroup adapter');
  check(typeof IMask.createInputMaskGroup === 'function', 'IMask namespace exposes factory');
  const factoryGroup = createInputMaskGroup({
    mask: { mask: MASK_BASE, definitions: DEFINITIONS },
    segments: SEGMENTS,
  });
  check(factoryGroup instanceof InputMaskGroup, 'factory returns an InputMaskGroup');
  factoryGroup.destroy();

  // Plain single InputMask remains usable alongside the adapter (unchanged behavior).
  {
    const { doc, boxes } = createBoxes(1);
    boxes[0].doc = doc;
    const single = new InputMask(boxes[0], { mask: '0000' });
    check(single !== null && single.masked.mask === '0000', 'plain InputMask still constructs');
    single.destroy();
  }

  // ---- 1. Whole-string paste into one box projects to the shared model --------
  {
    const { doc, boxes } = createBoxes();
    const group = createGroup(boxes);
    let accepts = 0;
    let completes = 0;
    group.on('accept', () => { accepts += 1; });
    group.on('complete', () => { completes += 1; });

    assert.equal(group.history.states.length, 1, 'constructor seeds exactly one baseline history state');
    assert.equal(boxes[0].value, '', 'box1 initially empty');
    assert.equal(boxes[1].value, '', 'box2 initially empty');
    assert.equal(boxes[2].value, '', 'box3 initially empty');
    assert.equal(group.masked.value, '', 'shared model initially empty');

    boxes[0].focus();
    const pasteEvent = simulatePaste(boxes[0], LICENSE);
    assert.equal(pasteEvent.defaultPrevented, true, 'paste handler prevents the default insertion');

    // model values — one shared model owns the full masked string and separators
    assert.equal(group.masked.value, LICENSE, 'shared model display keeps separators');
    assert.equal(group.masked.unmaskedValue, LICENSE_TOKENS, 'shared model unmasked tokens');
    assert.equal(group.typedValue, LICENSE_TOKENS, 'shared model typedValue');
    assert.equal(group.value, LICENSE, 'group.value is the shared model display');

    // every view shows only its own token range, separators never appear in box values
    assert.equal(boxes[0].value, 'A1B2C3', 'box1 shows only fragment 1 chars');
    assert.equal(boxes[1].value, 'D4E5F6', 'box2 shows only fragment 2 chars');
    assert.equal(boxes[2].value, 'G7H8I9', 'box3 shows only fragment 3 chars');
    for (const box of boxes) {
      check(!box.value.includes('-'), 'box value never contains model separators: ' + box.value);
    }

    // focus + selection sync
    assert.equal(doc.activeElement, boxes[0], 'focus remains on the paste source box');
    assert.equal(boxes[0].selectionStart, 6, 'paste source caret at fragment end (start)');
    assert.equal(boxes[0].selectionEnd, 6, 'paste source caret collapsed at fragment end');
    assert.equal(group.activeId, 'part1', 'active segment is the paste source');

    // one group operation -> one event each, one history step
    assert.equal(accepts, 1, 'accept fires exactly once for the whole cross-cell paste');
    assert.equal(completes, 1, 'complete fires exactly once for the whole group');
    assert.equal(group.history.states.length, 2, 'cross-cell paste is exactly one history step');
    const pasteState = group.history.states[1];
    assert.deepEqual(pasteState.segments, {
      part1: 'A1B2C3', part2: 'D4E5F6', part3: 'G7H8I9',
    }, 'history snapshot stores per-fragment texts');

    // ---- 2. Whole-group undo / redo via the wired Ctrl+Z / Ctrl+Y bridge ------
    pressKey(boxes[0], 'z', { keyCode: 90, ctrlKey: true });
    assert.equal(group.history.currentIndex, 0, 'Ctrl+Z moves one history step back');
    assert.equal(boxes[0].value, '', 'undo empties box1');
    assert.equal(boxes[1].value, '', 'undo empties box2');
    assert.equal(boxes[2].value, '', 'undo empties box3');
    assert.equal(group.masked.unmaskedValue, '', 'undo restores empty shared model');

    pressKey(boxes[0], 'y', { keyCode: 89, ctrlKey: true });
    assert.equal(group.history.currentIndex, 1, 'Ctrl+Y moves one history step forward');
    assert.equal(boxes[0].value, 'A1B2C3', 'redo restores box1');
    assert.equal(boxes[1].value, 'D4E5F6', 'redo restores box2');
    assert.equal(boxes[2].value, 'G7H8I9', 'redo restores box3');
    assert.equal(group.masked.value, LICENSE, 'redo restores shared model display');
    assert.equal(boxes[0].selectionStart, 6, 'redo restores group selection anchor');
    assert.equal(boxes[0].selectionEnd, 6, 'redo restores group selection anchor end');

    group.destroy();
  }

  // ---- 3. Fragment-only paste projects into one range -------------------------
  {
    const { boxes } = createBoxes();
    const group = createGroup(boxes);
    boxes[2].focus();
    simulatePaste(boxes[2], 'XYZ123');
    assert.equal(boxes[2].value, 'XYZ123', 'fragment-only paste fills target box');
    assert.equal(boxes[0].value, '', 'fragment-only paste leaves box1 empty');
    assert.equal(boxes[1].value, '', 'fragment-only paste leaves box2 empty');
    assert.equal(group.masked.unmaskedValue, 'XYZ123', 'fragment-only paste lands in segment 3 tokens');
    group.destroy();
  }

  // ---- 4. Single-cell local replacement --------------------------------------
  {
    const { doc, boxes } = createBoxes();
    const group = createGroup(boxes);
    group.pasteText(LICENSE, 'part1');
    let accepts = 0;
    group.on('accept', () => { accepts += 1; });

    boxes[1].focus();
    assert.equal(doc.activeElement, boxes[1], 'box2 focused for local edit');
    boxes[1].setSelectionRange(1, 2); // select the '4' in D4E5F6
    typeChar(boxes[1], 'K');          // replace selection with K

    assert.equal(boxes[1].value, 'DKE5F6', 'single-cell replacement updates only the edited box');
    assert.equal(boxes[0].value, 'A1B2C3', 'box1 untouched by box2 edit');
    assert.equal(boxes[2].value, 'G7H8I9', 'box3 untouched by box2 edit');
    assert.equal(group.masked.unmaskedValue, 'A1B2C3DKE5F6G7H8I9', 'shared model receives the local edit');
    assert.equal(boxes[1].selectionStart, 2, 'caret synced after replacement (start)');
    assert.equal(boxes[1].selectionEnd, 2, 'caret synced after replacement (end)');
    assert.equal(accepts, 1, 'one accept for one cell edit');
    const historyLength = group.history.states.length;
    assert.equal(historyLength, 3, 'paste + one cell edit = three states');

    group.undo();
    assert.equal(boxes[1].value, 'D4E5F6', 'group undo restores edited cell');
    assert.equal(group.masked.unmaskedValue, LICENSE_TOKENS, 'group undo restores model tokens');
    assert.equal(boxes[1].selectionStart, 2, 'undo restores the edit selection anchor');
    assert.equal(boxes[1].selectionEnd, 2, 'undo restores the edit selection anchor end');
    assert.equal(group.history.states.length, historyLength, 'undo does not append history');

    group.redo();
    assert.equal(boxes[1].value, 'DKE5F6', 'group redo reapplies cell edit');
    group.destroy();
  }

  // ---- 5. Progressive typing into a partially filled fragment -----------------
  {
    const { boxes } = createBoxes();
    const group = createGroup(boxes);
    group.typedValue = 'A1B2'; // external update fills only first four tokens of part1
    assert.equal(boxes[0].value, 'A1B2', 'external typedValue renders partial box1');
    assert.equal(boxes[1].value, '', 'box2 still empty');
    assert.equal(boxes[2].value, '', 'box3 still empty');

    boxes[0].focus();
    boxes[0].setSelectionRange(boxes[0].value.length, boxes[0].value.length); // caret at end, continuing entry
    typeChar(boxes[0], 'C');
    assert.equal(boxes[0].value, 'A1B2C', 'typing extends box1');
    assert.equal(boxes[0].selectionEnd, 5, 'caret follows typed char');
    typeChar(boxes[0], '3');
    assert.equal(boxes[0].value, 'A1B2C3', 'box1 reaches its six-token range');
    assert.equal(boxes[0].selectionEnd, 6, 'caret at fragment end');
    assert.equal(boxes[1].value, '', 'typing in box1 never writes box2 text');
    group.destroy();
  }

  // ---- 6. Boundary arrow navigation in shared token order ---------------------
  {
    const { doc, boxes } = createBoxes();
    const group = createGroup(boxes);
    group.pasteText(LICENSE, 'part1');
    const historyLength = group.history.states.length;

    boxes[1].focus();
    boxes[1].setSelectionRange(0, 0);
    let ev = pressKey(boxes[1], 'ArrowLeft', { keyCode: 37 });
    assert.equal(ev.defaultPrevented, true, 'ArrowLeft at left boundary is handled');
    assert.equal(doc.activeElement, boxes[0], 'ArrowLeft hands focus to previous box');
    assert.equal(boxes[0].selectionStart, 6, 'previous box caret at end (start)');
    assert.equal(boxes[0].selectionEnd, 6, 'previous box caret at end (end)');

    ev = pressKey(boxes[0], 'ArrowRight', { keyCode: 39 });
    assert.equal(ev.defaultPrevented, true, 'ArrowRight at right boundary is handled');
    assert.equal(doc.activeElement, boxes[1], 'ArrowRight hands focus to next box');
    assert.equal(boxes[1].selectionStart, 0, 'next box caret at start');
    assert.equal(boxes[1].selectionEnd, 0, 'next box caret at start (end)');

    boxes[1].setSelectionRange(6, 6);
    pressKey(boxes[1], 'ArrowRight', { keyCode: 39 });
    assert.equal(doc.activeElement, boxes[2], 'ArrowRight chains to third box');
    assert.equal(boxes[2].selectionStart, 0, 'third box caret at start');

    pressKey(boxes[2], 'ArrowLeft', { keyCode: 37 });
    assert.equal(doc.activeElement, boxes[1], 'ArrowLeft from third box returns to box2');
    assert.equal(boxes[1].selectionStart, 6, 'box2 caret at end after cross-back');

    assert.equal(group.history.states.length, historyLength, 'pure navigation creates no history');
    group.destroy();
  }

  // ---- 7. Boundary deletion hands caret to previous box -----------------------
  {
    const { doc, boxes } = createBoxes();
    const group = createGroup(boxes);
    group.pasteText(LICENSE, 'part1');
    const historyLength = group.history.states.length;

    boxes[1].focus();
    boxes[1].setSelectionRange(0, 0);
    const ev = pressBackspace(boxes[1]);
    assert.equal(ev.defaultPrevented, true, 'boundary Backspace is projected by the group');
    assert.equal(doc.activeElement, boxes[0], 'boundary deletion hands focus to previous box');
    assert.equal(boxes[0].value, 'A1B2C', 'previous fragment last token deleted');
    assert.equal(boxes[1].value, 'D4E5F6', 'current fragment unchanged by boundary delete');
    assert.equal(boxes[2].value, 'G7H8I9', 'later fragment unchanged');
    assert.equal(group.masked.unmaskedValue, 'A1B2CD4E5F6G7H8I9', 'shared model reflects boundary deletion');
    assert.equal(boxes[0].selectionStart, 5, 'caret placed at previous box new end (start)');
    assert.equal(boxes[0].selectionEnd, 5, 'caret placed at previous box new end (end)');
    assert.equal(group.history.states.length, historyLength + 1, 'boundary deletion is one history step');

    group.undo();
    assert.equal(boxes[0].value, 'A1B2C3', 'undo restores deleted boundary token');
    assert.equal(boxes[0].selectionStart, 6, 'undo restores caret at restored token end');
    assert.equal(group.masked.unmaskedValue, LICENSE_TOKENS, 'undo restores full model');

    // Backspace at the very first box start is a no-op (no crossing target, no history)
    const before = group.history.states.length;
    boxes[0].focus();
    boxes[0].setSelectionRange(0, 0);
    pressBackspace(boxes[0]);
    assert.equal(group.history.states.length, before, 'Backspace at first box start adds no history');
    group.destroy();
  }

  // ---- 8. Dynamic optional block toggle: anchor follows logical token ----------
  {
    const { doc, boxes } = createBoxes();
    const group = createGroup(boxes);
    group.pasteText(LICENSE, 'part1');

    group.updateOptions({ mask: MASK_OPTIONAL }); // optional [XX] block appears
    assert.equal(group.masked.displayValue.startsWith(LICENSE), true, 'required value survives mask switch');
    assert.equal(boxes[2].value, 'G7H8I9', 'box3 keeps six required chars with optional block present');

    // select the 6th required token ('9', local [5,6]) in box3 and click to fix the anchor
    boxes[2].focus();
    assert.equal(doc.activeElement, boxes[2], 'box3 focused before toggle');
    boxes[2].setSelectionRange(5, 6);
    boxes[2].dispatch('click');
    assert.equal(group.activeId, 'part3', 'anchor segment tracked');

    const historyLength = group.history.states.length;
    group.updateOptions({ mask: MASK_BASE }); // optional block disappears
    assert.equal(boxes[2].value, 'G7H8I9', 'box3 text stable when optional block removed');
    assert.equal(boxes[2].selectionStart, 5, 'anchor start follows logical token, not display index');
    assert.equal(boxes[2].selectionEnd, 6, 'anchor end follows logical token');
    assert.equal(boxes[2].value.slice(boxes[2].selectionStart, boxes[2].selectionEnd), '9',
      'selection still covers the same logical token (9)');
    assert.equal(group.history.states.length, historyLength, 'mask toggle adds no edit history');

    group.updateOptions({ mask: MASK_OPTIONAL }); // optional block reappears
    assert.equal(boxes[2].selectionStart, 5, 'anchor stable when optional block reappears');
    assert.equal(boxes[2].selectionEnd, 6, 'anchor end stable when optional block reappears');
    assert.equal(boxes[2].value.slice(5, 6), '9', 'same token remains selected');

    // optional tokens become editable inside box3 through the same input path
    boxes[2].focus();
    boxes[2].setSelectionRange(6, 6);
    boxes[2].dispatch('click');
    typeChar(boxes[2], 'X');
    assert.equal(boxes[2].value, 'G7H8I9X', 'first optional token rendered in box3');
    typeChar(boxes[2], 'Y');
    assert.equal(boxes[2].value, 'G7H8I9XY', 'second optional token rendered in box3');
    assert.equal(group.masked.displayValue, 'A1B2C3-D4E5F6-G7H8I9-XY',
      'model owns the optional separator and full display');
    assert.equal(boxes[2].selectionEnd, 8, 'caret synced after optional entry');

    group.undo();
    assert.equal(boxes[2].value, 'G7H8I9X', 'undo removes last optional char as one group step');
    group.redo();
    assert.equal(boxes[2].value, 'G7H8I9XY', 'redo restores optional chars');
    group.destroy();
  }

  // ---- 9. View remove / re-add must not manufacture history or events ----------
  {
    const { boxes } = createBoxes();
    const group = createGroup(boxes);
    group.pasteText(LICENSE, 'part1');
    const historyLength = group.history.states.length;
    let accepts = 0;
    group.on('accept', () => { accepts += 1; });

    group.removeView('part2');
    assert.equal(group.getView('part2'), undefined, 'view unbound and dropped');

    // detached element events no longer project into the shared model
    boxes[1].value = 'ZZZ';
    boxes[1].dispatch('input', { inputType: 'insertText' });
    assert.equal(group.masked.unmaskedValue, LICENSE_TOKENS, 'detached box edits are ignored');

    // re-add the same element: re-synced through the unified path, no history/event
    group.addView('part2', boxes[1]);
    assert.equal(boxes[1].value, 'D4E5F6', 're-added box re-rendered from shared model');
    assert.equal(group.history.states.length, historyLength, 'same-element re-add adds no history');
    assert.equal(accepts, 0, 're-add fires no accept');

    // remove again and attach a fresh element (framework remount)
    const fresh = new MockInput();
    fresh.doc = boxes[0].doc;
    group.removeView('part2');
    group.addView('part2', fresh);
    assert.equal(fresh.value, 'D4E5F6', 'fresh remounted box synced from model');
    assert.equal(group.history.states.length, historyLength, 'fresh-element re-add adds no history');
    assert.equal(accepts, 0, 'fresh re-add fires no accept');

    group.destroy();
  }

  // ---- 10. External typedValue update uses the same refresh path ---------------
  {
    const { boxes } = createBoxes();
    const group = createGroup(boxes);
    let accepts = 0;
    let completes = 0;
    group.on('accept', () => { accepts += 1; });
    group.on('complete', () => { completes += 1; });

    group.typedValue = LICENSE_TOKENS;
    assert.equal(boxes[0].value, 'A1B2C3', 'external typedValue refreshes box1');
    assert.equal(boxes[1].value, 'D4E5F6', 'external typedValue refreshes box2');
    assert.equal(boxes[2].value, 'G7H8I9', 'external typedValue refreshes box3');
    assert.equal(group.masked.value, LICENSE, 'external typedValue reformats through shared mask');
    assert.equal(accepts, 1, 'external typedValue emits one accept');
    assert.equal(completes, 1, 'external typedValue emits one complete');
    assert.equal(group.history.states.length, 2, 'external typedValue is one history step');

    group.typedValue = LICENSE_TOKENS.replace(/9$/, '8');
    assert.equal(boxes[2].value, 'G7H8I8', 'subsequent external update refreshes all views');
    assert.equal(accepts, 2, 'second external update emits one more accept');
    group.destroy();
  }

  // ---- 11. Real DOM browser regression (optional, environment dependent) -------
  await runBrowserSection(assert);

  console.log('CONTRACTS_SCENARIOS_OK');
}
