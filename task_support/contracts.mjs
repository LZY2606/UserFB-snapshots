// Contract tests for the Coloris gradient (multi-stop) mode.
//
// Everything goes through the real production entry point (src/coloris.js)
// inside a Happy DOM window: real DOM nodes, real event dispatch and the real
// color controls. Happy DOM has no layout engine and no native pointer
// capture, so the tests provide (a) fixed element dimensions / track
// rectangles, exactly as a headless adapter must, and (b) Happy DOM's own
// Element.setPointerCapture implementation, which the production code drives
// through the standard Pointer Events APIs.
//
// The canvas host below is a *faithful host for the supported Coloris color
// syntaxes* only: #rgb, #rrggbb, #rrggbbaa and rgb()/rgba(). It is not a
// general CSS color parser and does no drawing; gradient hex stops are in fact
// parsed by the production code without touching the canvas at all.

import { createHost } from './dom-host.mjs';

const PLAIN_VALUE = '#ff0000';
const G1_VALUE = 'linear-gradient(90deg, #ff0000 0%, #0000ff 100%)';
const G2_VALUE = 'linear-gradient(90deg, #111111 0%, #22222280 50%, #333333 100%)';
const BAD_VALUE = 'linear-gradient(45deg, #ff0000 0%, #0000ff 100%)';
const MARKUP =
  '<input id="plain" data-coloris value="' + PLAIN_VALUE + '">' +
  '<input id="g1" class="grad" data-coloris value="' + G1_VALUE + '">' +
  '<input id="g2" class="grad" data-coloris value="' + G2_VALUE + '">' +
  '<input id="bad" class="grad" data-coloris value="' + BAD_VALUE + '">';

/**
 * Minimal faithful canvas 2d color host for the supported color syntaxes.
 */
function installColorCanvasHost(window) {
  const proto = window.HTMLCanvasElement.prototype;
  const original = proto.getContext;

  function toHex2(value) {
    const hex = Math.round(value).toString(16);
    return hex.length < 2 ? '0' + hex : hex;
  }

  function parseColor(str) {
    const value = str.trim().toLowerCase();
    let r, g, b, a = 1;

    let match = /^#([0-9a-f]{3}|[0-9a-f]{6}|[0-9a-f]{8})$/.exec(value);
    if (match) {
      let hex = match[1];
      if (hex.length === 3) {
        hex = hex.split('').map(ch => ch + ch).join('');
      }
      r = parseInt(hex.slice(0, 2), 16);
      g = parseInt(hex.slice(2, 4), 16);
      b = parseInt(hex.slice(4, 6), 16);
      if (hex.length === 8) {
        a = parseInt(hex.slice(6, 8), 16) / 255;
      }
    } else if ((match = /^rgba?\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*(?:,\s*([\d.]+)\s*)?\)$/.exec(value))) {
      r = +match[1]; g = +match[2]; b = +match[3];
      a = match[4] === undefined ? 1 : +match[4];
    } else {
      return null;
    }

    return `#${toHex2(r)}${toHex2(g)}${toHex2(b)}${toHex2(a * 255)}`;
  }

  proto.getContext = function (type) {
    if (type !== '2d') {
      throw new Error('Only 2d color normalization is supported');
    }

    let value = '#000000';
    return {
      get fillStyle() {
        return value;
      },
      set fillStyle(next) {
        if (next === '#000') {
          value = '#000000';
          return;
        }
        const parsed = parseColor(next);
        if (!parsed) {
          throw new Error(`Unsupported color syntax: ${next}`);
        }
        value = parsed;
      }
    };
  };

  return () => {
    proto.getContext = original;
  };
}

async function setup() {
  const host = createHost(MARKUP);
  const { window: w, document: d, clock } = host;
  const restoreCanvas = installColorCanvasHost(w);

  host.load('../src/coloris.js');
  d.dispatchEvent(new w.Event('DOMContentLoaded'));
  w.Coloris({ el: '[data-coloris]', focusInput: false, selectInput: false, closeButton: true });
  w.Coloris.setInstance('.grad', { gradient: true, alpha: true });

  const picker = d.querySelector('#clr-picker');
  const track = d.querySelector('#clr-stop-track');
  const colorArea = d.querySelector('#clr-color-area');
  const colorValue = d.querySelector('#clr-color-value');
  const hueSlider = d.querySelector('#clr-hue-slider');
  const alphaSlider = d.querySelector('#clr-alpha-slider');
  const positionInput = d.querySelector('#clr-stop-position');
  const addButton = d.querySelector('#clr-stop-add');
  const deleteButton = d.querySelector('#clr-stop-delete');

  // Fixed layout substitutes: Happy DOM performs no layout
  Object.defineProperty(colorArea, 'offsetWidth', { configurable: true, value: 100 });
  Object.defineProperty(colorArea, 'offsetHeight', { configurable: true, value: 100 });
  track.getBoundingClientRect = () => new w.DOMRect(0, 0, 200, 28);

  const field = id => d.querySelector('#' + id);
  const click = el => el.dispatchEvent(new w.MouseEvent('click', { bubbles: true }));
  const stopButtons = () => [...d.querySelectorAll('.clr-stop')];
  const activeButton = () => d.querySelector('.clr-stop.clr-active');
  const pointer = (type, init) => new w.PointerEvent(type, { bubbles: true, cancelable: true, ...init });
  const key = (target, init) => target.dispatchEvent(new w.KeyboardEvent('keydown', { bubbles: true, cancelable: true, ...init }));
  const countEvents = (el, type) => {
    const counter = { count: 0 };
    el.addEventListener(type, () => counter.count++);
    return counter;
  };

  return {
    host, w, d, clock, picker, track, colorArea, colorValue, hueSlider, alphaSlider,
    positionInput, addButton, deleteButton, field, click, stopButtons, activeButton,
    pointer, key, countEvents, restoreCanvas,
    dispose: async () => {
      restoreCanvas();
      await host.dispose();
    }
  };
}

// ---------------------------------------------------------------------------
// identity: stable stop ids, ordering rules, selection and member operations
// ---------------------------------------------------------------------------
export async function identity(check) {
  const t = await setup();
  try {
    const { w, d, picker, track, colorValue, positionInput, addButton, deleteButton,
            field, click, stopButtons, activeButton, pointer, countEvents } = t;

    click(field('g1'));
    check.ok(picker.classList.contains('clr-open'), 'gradient picker opens');
    check.equal(picker.dataset.gradient, 'true', 'picker is flagged as gradient');

    let buttons = stopButtons();
    check.equal(buttons.length, 2, 'two stops are rendered');
    check.ok(buttons[0].dataset.stopId && buttons[0].dataset.stopId !== buttons[1].dataset.stopId,
      'stops expose distinct stable data-stop-id values');
    check.equal(buttons.map(b => b.getAttribute('aria-valuenow')), ['0', '100'],
      'stops render in ascending position order');
    check.equal(activeButton().dataset.stopId, buttons[0].dataset.stopId, 'first stop is active on open');
    check.equal(colorValue.value, '#ff0000ff', 'color text shows the active stop as 8-digit hex');

    // Selecting another stop never fires a field input event
    const inputs = countEvents(field('g1'), 'input');
    click(buttons[1]);
    check.equal(activeButton().dataset.stopId, buttons[1].dataset.stopId, 'clicked stop becomes active');
    check.equal(colorValue.value, '#0000ffff', 'color text follows the selected stop');
    check.equal(positionInput.value, '100', 'position field follows the selected stop');
    check.equal(inputs.count, 0, 'switching the active stop fires no input');

    // Same-position hard edge: add a stop at 0%, next to the existing 0% stop
    click(buttons[0]);
    positionInput.value = '0';
    positionInput.dispatchEvent(new w.Event('change', { bubbles: true }));
    addButton.click();
    buttons = stopButtons();
    check.equal(buttons.length, 3, 'add creates a third stop');
    const samePosition = buttons.filter(b => b.getAttribute('aria-valuenow') === '0');
    check.equal(samePosition.length, 2, 'two stops may share position 0%');

    // Both coincident stops are independently selectable, creation order kept
    const selectionInputs = countEvents(field('g1'), 'input');
    const [firstAtZero, secondAtZero] = samePosition;
    click(secondAtZero);
    check.equal(activeButton().dataset.stopId, secondAtZero.dataset.stopId, 'second coincident stop selects');
    click(firstAtZero);
    check.equal(activeButton().dataset.stopId, firstAtZero.dataset.stopId, 'first coincident stop selects back');
    check.equal(selectionInputs.count, 0, 'coincident stop selection fires no input');

    // Deleting the active stop selects its sorted successor (the other 0% stop)
    deleteButton.click();
    check.equal(activeButton().dataset.stopId, secondAtZero.dataset.stopId,
      'successor in sorted order becomes active after delete');
    check.equal(stopButtons().length, 2, 'delete removes exactly one stop');
    check.ok(deleteButton.disabled, 'delete is disabled with only two stops left');

    // With no successor, the predecessor in sorted order becomes active
    positionInput.value = '40';
    positionInput.dispatchEvent(new w.Event('change', { bubbles: true }));
    addButton.click();
    positionInput.value = '80';
    positionInput.dispatchEvent(new w.Event('change', { bubbles: true }));
    addButton.click();
    const ordered = stopButtons();
    const lastStop = ordered[ordered.length - 1];
    const predecessor = ordered[ordered.length - 2];
    click(lastStop);
    deleteButton.click();
    check.equal(activeButton().dataset.stopId, predecessor.dataset.stopId,
      'the predecessor becomes active when the last sorted stop is deleted');
    while (stopButtons().length > 2) {
      deleteButton.click();
    }

    // Crossing keeps identity: put the first stop at 40%, then drag the
    // second stop (100%) left past it to 10%
    const [firstStop, secondStop] = stopButtons();
    const secondId = secondStop.dataset.stopId;
    t.positionInput.value = '40';
    t.positionInput.dispatchEvent(new w.Event('change', { bubbles: true }));

    secondStop.dispatchEvent(pointer('pointerdown', { pointerId: 1, clientX: 200 }));
    track.dispatchEvent(pointer('pointermove', { pointerId: 1, clientX: 20 }));
    check.equal(activeButton().dataset.stopId, secondId, 'dragged stop stays active while crossing');
    track.dispatchEvent(pointer('pointerup', { pointerId: 1, clientX: 20 }));
    buttons = stopButtons();
    check.equal(buttons[0].dataset.stopId, secondId, 'the crossed stop is reordered to the front');
    check.equal(buttons[0].getAttribute('aria-valuenow'), '10', 'crossed stop keeps its dragged position');
    check.ok(buttons[0] === secondStop, 'the same DOM node (stable id) is reused, not recreated');

    // Upper member limit
    for (let i = stopButtons().length; i < 8; i++) {
      addButton.click();
    }
    check.equal(stopButtons().length, 8, 'stops can be added up to eight');
    check.ok(addButton.disabled, 'add is disabled at eight stops');
    const before = stopButtons().length;
    addButton.click();
    check.equal(stopButtons().length, before, 'no ninth stop is created');
  } finally {
    await t.dispose();
  }
}

// ---------------------------------------------------------------------------
// gesture: pointer capture gestures, cancellation, keyboard moves
// ---------------------------------------------------------------------------
export async function gesture(check) {
  const t = await setup();
  try {
    const { w, d, track, field, click, stopButtons, activeButton, pointer, key } = t;

    click(field('g1'));
    const g1 = field('g1');
    const [stopA, stopB] = stopButtons();
    const idA = stopA.dataset.stopId;

    // clientX mapping: rounding and clipping against the fixed 200px rect
    stopA.dispatchEvent(pointer('pointerdown', { pointerId: 1, clientX: 0 }));
    check.ok(stopA.hasPointerCapture(1), 'the initiating pointer is captured');
    track.dispatchEvent(pointer('pointermove', { pointerId: 1, clientX: 51 }));
    check.equal(activeButton().getAttribute('aria-valuenow'), '26', 'clientX maps and rounds to 26%');
    track.dispatchEvent(pointer('pointermove', { pointerId: 1, clientX: -50 }));
    check.equal(activeButton().getAttribute('aria-valuenow'), '0', 'positions clip at 0%');
    track.dispatchEvent(pointer('pointermove', { pointerId: 1, clientX: 999 }));
    check.equal(activeButton().getAttribute('aria-valuenow'), '100', 'positions clip at 100%');

    // A second pointer can neither start nor alter the gesture
    stopB.dispatchEvent(pointer('pointerdown', { pointerId: 2, clientX: 100 }));
    track.dispatchEvent(pointer('pointermove', { pointerId: 2, clientX: 0 }));
    check.equal(activeButton().dataset.stopId, idA, 'another pointer cannot hijack the drag');
    track.dispatchEvent(pointer('pointerup', { pointerId: 1, clientX: 999 }));
    const committed = g1.value;
    track.dispatchEvent(pointer('pointerup', { pointerId: 1, clientX: 0 }));
    check.equal(g1.value, committed, 'a repeated pointerup produces no extra change');

    // Cancel restores the position but keeps color edits made in between
    stopA.dispatchEvent(pointer('pointerdown', { pointerId: 3, clientX: 200 }));
    track.dispatchEvent(pointer('pointermove', { pointerId: 3, clientX: 50 }));
    t.alphaSlider.value = '50';
    t.alphaSlider.dispatchEvent(new w.Event('input', { bubbles: true }));
    check.ok(g1.value.includes('#ff000080 25%'), 'color control edits the dragged stop mid-gesture');
    track.dispatchEvent(pointer('pointercancel', { pointerId: 3, clientX: 50 }));
    check.ok(g1.value.includes('#ff000080 100%'), 'cancel restores the drag start position');
    check.ok(!g1.value.includes('25%'), 'the moved position is fully withdrawn');
    check.ok(g1.value.includes('#ff000080'), 'cancel does not roll back the color edit');
    check.equal(activeButton().dataset.stopId, idA, 'activity stays on the canceled stop id');

    // lostpointercapture behaves like cancellation
    stopA.dispatchEvent(pointer('pointerdown', { pointerId: 4, clientX: 200 }));
    track.dispatchEvent(pointer('pointermove', { pointerId: 4, clientX: 100 }));
    track.dispatchEvent(pointer('lostpointercapture', { pointerId: 4, clientX: 100 }));
    check.equal(activeButton().getAttribute('aria-valuenow'), '100', 'lostpointercapture restores the position');

    // Keyboard moves: 1%, 10%, Home/End, focus retained by stable id
    key(stopA, { key: 'Home' });
    check.equal(stopA.getAttribute('aria-valuenow'), '0', 'Home jumps to 0%');
    key(stopA, { key: 'ArrowRight' });
    check.equal(stopA.getAttribute('aria-valuenow'), '1', 'arrow right moves 1%');
    key(stopA, { key: 'ArrowRight', shiftKey: true });
    check.equal(stopA.getAttribute('aria-valuenow'), '11', 'shift+arrow right moves 10%');
    key(stopA, { key: 'End' });
    check.equal(stopA.getAttribute('aria-valuenow'), '100', 'End jumps to 100%');
    check.equal(d.activeElement.dataset.stopId, idA, 'focus follows the stable id after reordering');
    check.equal(activeButton().dataset.stopId, idA, 'activity follows the stable id after reordering');
    key(stopA, { key: 'Home' });
    key(stopA, { key: 'ArrowLeft' });
    check.equal(stopA.getAttribute('aria-valuenow'), '0', 'keyboard moves also clip at 0%');

    // Late events after the picker closes are inert
    stopA.dispatchEvent(pointer('pointerdown', { pointerId: 5, clientX: 0 }));
    w.Coloris.close(false);
    t.clock.tick(0);
    const closedValue = g1.value;
    let threw = false;
    try {
      track.dispatchEvent(pointer('pointermove', { pointerId: 5, clientX: 120 }));
      track.dispatchEvent(pointer('pointerup', { pointerId: 5, clientX: 120 }));
      track.dispatchEvent(pointer('pointercancel', { pointerId: 5, clientX: 120 }));
    } catch (error) {
      threw = true;
    }
    check.ok(!threw, 'late pointer events after close do not throw');
    check.equal(g1.value, closedValue, 'late pointer events after close change nothing');

    // A stop removed mid-gesture: remaining pointer events become no-ops
    click(field('g1'));
    t.positionInput.value = '40';
    t.positionInput.dispatchEvent(new w.Event('change', { bubbles: true }));
    t.addButton.click();
    const active = activeButton();
    active.dispatchEvent(pointer('pointerdown', { pointerId: 6, clientX: 80 }));
    t.deleteButton.click();
    check.ok(!stopButtons().some(b => b.dataset.stopId === active.dataset.stopId), 'dragged stop was removed');
    const valueAfterDelete = g1.value;
    threw = false;
    try {
      track.dispatchEvent(pointer('pointermove', { pointerId: 6, clientX: 10 }));
      track.dispatchEvent(pointer('pointerup', { pointerId: 6, clientX: 10 }));
    } catch (error) {
      threw = true;
    }
    check.ok(!threw, 'events for a removed stop do not throw or wedge the gesture lock');
    check.equal(g1.value, valueAfterDelete, 'events for a removed stop change nothing');

    // The gesture lock is released: another stop can immediately be dragged
    const remaining = stopButtons()[0];
    const remainingId = remaining.dataset.stopId;
    remaining.dispatchEvent(pointer('pointerdown', { pointerId: 7, clientX: 0 }));
    track.dispatchEvent(pointer('pointermove', { pointerId: 7, clientX: 60 }));
    track.dispatchEvent(pointer('pointerup', { pointerId: 7, clientX: 60 }));
    check.equal(stopButtons().find(b => b.dataset.stopId === remainingId).getAttribute('aria-valuenow'),
      '30', 'new gestures still work after a mid-drag removal');
  } finally {
    await t.dispose();
  }
}

// ---------------------------------------------------------------------------
// session: open/preview/close flow, escape, cross-field and reentrant opens
// ---------------------------------------------------------------------------
export async function session(check) {
  const t = await setup();
  try {
    const { w, d, picker, track, field, click, stopButtons, pointer, countEvents } = t;
    const g1 = field('g1');
    const g2 = field('g2');
    const bad = field('bad');

    // Opening does not normalize the authored string
    click(g1);
    check.equal(g1.value, G1_VALUE, 'the original field string is untouched on open');
    check.equal(stopButtons().length, 2, 'the session parses two stops');

    // The first real edit normalizes the whole string to the fixed format
    t.alphaSlider.value = '50';
    t.alphaSlider.dispatchEvent(new w.Event('input', { bubbles: true }));
    check.ok(/^linear-gradient\(90deg, #[0-9a-f]{8} \d{1,3}%, #[0-9a-f]{8} \d{1,3}%\)$/.test(g1.value),
      'edits serialize to lowercase 8-digit hex with a fixed 90deg header');

    // Inside the input callback the field, track and controls already agree
    let callbackSnapshot = null;
    const consistencyHandler = () => {
      callbackSnapshot = {
        field: g1.value,
        track: t.track.style.background,
        text: t.colorValue.value,
        active: t.activeButton().dataset.stopId,
        position: t.positionInput.value
      };
    };
    g1.addEventListener('input', consistencyHandler);
    t.alphaSlider.value = '20';
    t.alphaSlider.dispatchEvent(new w.Event('input', { bubbles: true }));
    g1.removeEventListener('input', consistencyHandler);
    check.ok(callbackSnapshot && callbackSnapshot.field === g1.value, 'callback sees the committed field value');
    check.ok(callbackSnapshot.track.includes(g1.value.match(/#[0-9a-f]{8} \d{1,3}%/g)[0]),
      'callback sees a track painted from the same stops');
    check.equal(callbackSnapshot.text, t.colorValue.value, 'callback sees the synced color text');
    check.equal(callbackSnapshot.position, t.positionInput.value, 'callback sees the synced position field');
    w.Coloris.close(true);
    t.clock.tick(0);
    check.equal(g1.value, G1_VALUE, 'escape path restores the exact original string');
    check.equal(picker.classList.contains('clr-open'), false, 'escape hides the picker');

    // Escape fires exactly one restore input and never a change
    click(g1);
    t.alphaSlider.value = '25';
    t.alphaSlider.dispatchEvent(new w.Event('input', { bubbles: true }));
    t.positionInput.value = '60';
    t.positionInput.dispatchEvent(new w.Event('change', { bubbles: true }));
    t.addButton.click();
    check.equal(stopButtons().length, 3, 'session has an added stop before escape');
    const restoreInputs = countEvents(g1, 'input');
    const restoreChanges = countEvents(g1, 'change');
    d.dispatchEvent(new w.KeyboardEvent('keydown', { key: 'Escape', bubbles: true }));
    check.equal(restoreInputs.count, 1, 'escape emits a single restore input when something changed');
    t.clock.tick(0);
    check.equal(restoreChanges.count, 0, 'escape never emits a change');
    check.equal(g1.value, G1_VALUE, 'escape restops stops and string together');

    // Reopening proves the whole stop state (members, colors and positions)
    // was restored, not just the serialized string
    click(g1);
    check.equal(stopButtons().length, 2, 'the added stop is gone after restore');
    check.equal(stopButtons().map(b => b.getAttribute('aria-valuenow')), ['0', '100'],
      'restored stop positions match the original string');
    check.equal(t.colorValue.value, '#ff0000ff', 'restored active color matches the original first stop');
    w.Coloris.close(true);
    t.clock.tick(0);

    // Committing without edits emits no change; committing edits emits one
    click(g1);
    const noopChanges = countEvents(g1, 'change');
    d.querySelector('#clr-close').click();
    t.clock.tick(0);
    check.equal(noopChanges.count, 0, 'closing an untouched session emits no change');

    click(g1);
    t.alphaSlider.value = '75';
    t.alphaSlider.dispatchEvent(new w.Event('input', { bubbles: true }));
    const commitChanges = countEvents(g1, 'change');
    d.body.dispatchEvent(new w.MouseEvent('mousedown', { bubbles: true }));
    t.clock.tick(0);
    check.equal(commitChanges.count, 1, 'an outside mousedown commits exactly one change');
    check.equal(picker.classList.contains('clr-open'), false, 'outside mousedown closes the picker');

    // Cross-field: opening B while A is open commits A first, then B owns it
    click(g1);
    t.alphaSlider.value = '40';
    t.alphaSlider.dispatchEvent(new w.Event('input', { bubbles: true }));
    const crossChanges = countEvents(g1, 'change');
    click(g2);
    t.clock.tick(0);
    check.equal(crossChanges.count, 1, 'the previous field gets its deferred change');
    check.ok(picker.classList.contains('clr-open'), 'the shared picker stays open for the new field');
    check.equal(stopButtons().length, 3, 'the new field session renders its own stops');
    check.equal(g2.value, G2_VALUE, 'the new field value is not rewritten on open');
    const g2Before = g2.value;
    track.dispatchEvent(pointer('pointerup', { pointerId: 99, clientX: 10 }));
    check.equal(g2.value, g2Before, 'stale pointer tail events cannot modify the new field');

    // B remains fully editable after A's deferred change timer has flushed
    const g2Stops = stopButtons().map(b => b.dataset.stopId);
    t.alphaSlider.value = '10';
    t.alphaSlider.dispatchEvent(new w.Event('input', { bubbles: true }));
    check.ok(g2.value !== G2_VALUE, 'the new field still receives edits');
    check.equal(stopButtons().map(b => b.dataset.stopId), g2Stops, 'the new field keeps its own stop identities');
    w.Coloris.close(false);
    t.clock.tick(0);

    // Invalid value: field kept, aria-invalid set, picker refuses to open
    check.equal(bad.getAttribute('aria-invalid'), null, 'field starts without aria-invalid');
    click(bad);
    check.equal(bad.getAttribute('aria-invalid'), 'true', 'invalid gradient sets aria-invalid');
    check.equal(picker.classList.contains('clr-open'), false, 'the picker refuses to open for invalid input');
    click(field('plain'));
    check.equal(picker.dataset.gradient, 'false', 'refused instance options do not leak to the next field');
    w.Coloris.close(false);
    t.clock.tick(0);

    // Once corrected the same field opens and aria-invalid is cleared
    bad.value = G2_VALUE;
    click(bad);
    check.equal(bad.hasAttribute('aria-invalid'), false, 'a valid value clears aria-invalid');
    check.ok(picker.classList.contains('clr-open'), 'the corrected field opens normally');
    w.Coloris.close(false);
    t.clock.tick(0);

    // An invalid field clicked while another session is open: the previous
    // session is committed and the shared picker is not left pointing at it
    click(g1);
    t.alphaSlider.value = '60';
    t.alphaSlider.dispatchEvent(new w.Event('input', { bubbles: true }));
    const invalidSwitchChanges = countEvents(g1, 'change');
    bad.value = BAD_VALUE;
    click(bad);
    t.clock.tick(0);
    check.equal(bad.getAttribute('aria-invalid'), 'true', 'the invalid field is marked');
    check.equal(picker.classList.contains('clr-open'), false, 'the picker is not left open on the previous field');
    check.equal(invalidSwitchChanges.count, 1, 'the previous session is still committed once');
    bad.value = G2_VALUE;

    // Reentrant open from an "open" callback: the last open wins
    const g2Current = g2.value;
    g1.addEventListener('open', () => click(g2), { once: true });
    click(g1);
    check.ok(picker.classList.contains('clr-open'), 'picker remains open after reentrant open');
    check.equal(stopButtons().length, 3, 'the reentrant field C owns the picker');
    check.equal(g2.value, g2Current, 'reentrant session starts from C own value without rewriting it');
    w.Coloris.close(false);
    t.clock.tick(0);

    // Reentrant open from a "close" callback: C stays open, A still finalizes
    click(g1);
    t.alphaSlider.value = '10';
    t.alphaSlider.dispatchEvent(new w.Event('input', { bubbles: true }));
    const reentrantChanges = countEvents(g1, 'change');
    const g2Untouched = g2.value;
    g1.addEventListener('close', () => click(g2), { once: true });
    w.Coloris.close(false);
    check.ok(picker.classList.contains('clr-open'), 'reentrant open keeps the singleton picker visible');
    check.equal(stopButtons().length, 3, 'the field opened from the close callback owns the picker');
    t.clock.tick(0);
    check.equal(reentrantChanges.count, 1, 'the closed field still finalizes its change exactly once');
    check.equal(g2.value, g2Untouched, 'the reentrant field is untouched by the previous finalization');
  } finally {
    await t.dispose();
  }
}

// ---------------------------------------------------------------------------
// fields: plain vs gradient fields, controls, serialization and previews
// ---------------------------------------------------------------------------
export async function fields(check) {
  const t = await setup();
  try {
    const { w, d, picker, field, click, stopButtons, activeButton, countEvents } = t;
    const plain = field('plain');
    const g1 = field('g1');

    // Plain single-color field behaves exactly as before
    click(plain);
    check.equal(picker.dataset.gradient, 'false', 'plain field opens in single color mode');
    check.equal(stopButtons().length, 0, 'no gradient stops exist for a plain field');
    t.alphaSlider.value = '50';
    t.alphaSlider.dispatchEvent(new w.Event('input', { bubbles: true }));
    check.equal(plain.value, '#ff00007f', 'alpha still edits the plain field');
    const plainChanges = countEvents(plain, 'change');
    w.Coloris.close(false);
    t.clock.tick(0);
    check.equal(plainChanges.count, 1, 'plain field still commits one change on close');

    // Opening a gradient field after a plain field leaks nothing
    click(g1);
    check.equal(picker.dataset.gradient, 'true', 'gradient mode is re-enabled per instance');
    check.equal(stopButtons().length, 2, 'gradient stops are rebuilt for the new session');
    check.equal(t.colorValue.value, '#ff0000ff', 'the active color comes from the stop, not the plain field');
    const sessionIds = stopButtons().map(b => b.dataset.stopId);

    // Every shared color control edits only the active stop, by stable id
    const activeId = activeButton().dataset.stopId;
    t.hueSlider.value = '120';
    t.hueSlider.dispatchEvent(new w.Event('input', { bubbles: true }));
    check.equal(activeButton().dataset.stopId, activeId, 'hue edit keeps the same active stop id');
    const afterHue = g1.value;
    check.ok(afterHue.startsWith('linear-gradient(90deg, #00ff00ff 0%'), 'hue edits the active stop color');

    w.Coloris.set({ swatches: ['#00ff00'] });
    d.querySelector('.clr-swatches button').click();
    check.equal(activeButton().dataset.stopId, activeId, 'swatch edit keeps the active stop id');
    check.ok(g1.value.includes('#00ff00ff 0%'), 'swatch edits the active stop color');

    t.colorValue.value = '#12345678';
    t.colorValue.dispatchEvent(new w.Event('change', { bubbles: true }));
    check.ok(g1.value.includes('#12345678 0%'), 'typed color text edits the active stop');
    const inactiveColor = stopButtons()[1].style.background;
    check.equal(inactiveColor, '#0000ffff', 'the inactive stop color is untouched');

    // Invalid typed text snaps back instead of corrupting the stop
    t.colorValue.value = 'not-a-color';
    t.colorValue.dispatchEvent(new w.Event('change', { bubbles: true }));
    check.equal(t.colorValue.value, '#12345678', 'invalid color text snaps back to the active stop color');
    check.ok(g1.value.includes('#12345678 0%'), 'invalid text does not modify the stop');

    // Position number field: applies, clamps and resyncs
    t.positionInput.value = '73';
    t.positionInput.dispatchEvent(new w.Event('change', { bubbles: true }));
    check.ok(g1.value.includes('#12345678 73%'), 'position field moves the active stop');
    t.positionInput.value = '250';
    t.positionInput.dispatchEvent(new w.Event('change', { bubbles: true }));
    check.equal(t.positionInput.value, '100', 'out-of-range position clamps and resyncs');
    t.positionInput.value = 'abc';
    t.positionInput.dispatchEvent(new w.Event('change', { bubbles: true }));
    check.equal(t.positionInput.value, '100', 'non-numeric position resyncs to the stop position');

    // Field-side preview tracks gradient vs plain values
    const wrapper = g1.parentNode;
    check.ok(wrapper.classList.contains('clr-gradient-field'), 'gradient field wrapper is marked');
    check.ok(wrapper.style.getPropertyValue('--clr-field-gradient').includes('linear-gradient(90deg'),
      'the wrapper preview carries the current gradient');

    // Close and reopen: a new session gets fresh ids and no leaked activity
    w.Coloris.close(false);
    t.clock.tick(0);
    click(g1);
    const reopenedIds = stopButtons().map(b => b.dataset.stopId);
    check.ok(reopenedIds.every(id => !sessionIds.includes(id)), 'new sessions issue fresh stable ids');
    check.equal(stopButtons().length, 2, 'reopened gradient parses the committed string');

    // Switching back to plain again drops every gradient artifact
    click(plain);
    check.equal(stopButtons().length, 0, 'plain reopen clears stop nodes');
    check.equal(picker.dataset.gradient, 'false', 'plain reopen clears the gradient flag');
    check.ok(!plain.parentNode.classList.contains('clr-gradient-field'), 'plain wrapper uses the color preview');

    // Strict fixed format: same positions allowed, always sorted, 2-8 stops
    const g2 = field('g2');
    w.Coloris.close(false);
    t.clock.tick(0);
    click(g2);
    t.positionInput.value = '50';
    t.positionInput.dispatchEvent(new w.Event('change', { bubbles: true }));
    t.addButton.click();
    const positions = [...g2.value.matchAll(/(\d{1,3})%/g)].map(m => +m[1]);
    check.ok(positions.every((p, i) => i === 0 || positions[i - 1] <= p), 'serialized positions stay sorted');
    check.ok(positions.filter(p => p === 50).length >= 2, 'duplicate positions serialize as a hard edge');
    check.ok(/^linear-gradient\(90deg, (#[0-9a-f]{8} \d{1,3}%(?:, )?){4}\)$/.test(g2.value),
      'canonical output keeps 90deg and lowercase 8-digit hex for every stop');

    // The faithful canvas host rejects syntax it does not claim to support
    check.throws(() => {
      const c = d.createElement('canvas');
      c.getContext('2d').fillStyle = 'cornflowerblue';
    }, Error, 'named CSS colors are outside the documented supported syntax');
  } finally {
    await t.dispose();
  }
}
