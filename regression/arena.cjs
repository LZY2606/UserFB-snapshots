'use strict';
// Regression checks for Hammer.PointerArena: routing, capture and lifecycle.
// Each group receives check(condition, message) and drives the library through
// the real event entry points (DOM dispatchEvent on elements/window).
const load = require('../task_support/load.cjs');

function setup() {
    const {Hammer, window, pointer} = load();
    const inner = window.document.getElementById('inner');
    const outer = window.document.getElementById('outer');
    const arena = new Hammer.PointerArena();
    const events = [];
    const record = name => e => events.push([name, e.type, e]);
    const innerMc = new Hammer.Manager(inner, {
        inputClass: Hammer.PointerEventInput,
        pointerArena: arena,
        pointerRole: 'drag',
        recognizers: []
    });
    innerMc.add(new Hammer.Pan({threshold: 0}));
    const outerMc = new Hammer.Manager(outer, {
        inputClass: Hammer.PointerEventInput,
        pointerArena: arena,
        pointerRole: 'transform',
        recognizers: []
    });
    const pinch = outerMc.add(new Hammer.Pinch({threshold: 0}));
    const rotate = outerMc.add(new Hammer.Rotate({threshold: 0}));
    pinch.recognizeWith(rotate);
    innerMc.on('panstart pan panend pancancel', record('inner'));
    outerMc.on('pinchstart pinch pinchend pinchcancel rotatestart rotate rotateend rotatecancel', record('outer'));
    const outerInputs = [];
    outerMc.on('hammer.input', input => outerInputs.push(input));
    return {Hammer, window, pointer, inner, outer, arena, events, outerInputs, innerMc, outerMc};
}

const ofType = (events, name, type) => events.filter(([n, t]) => n === name && t === type);
const has = (events, name, type) => ofType(events, name, type).length > 0;

function mockCapture(el, log, name) {
    const held = new Set();
    el.setPointerCapture = id => { log.push([name, 'set', id]); held.add(id); };
    el.releasePointerCapture = id => {
        log.push([name, 'release', id]);
        if (!held.has(id)) { throw new Error('NotFoundError'); }
        held.delete(id);
    };
    el.hasPointerCapture = id => held.has(id);
    return held;
}

// first finger picks the nearest drag manager, parents stay silent on the
// bubbled event; a second finger migrates the group to the deepest common
// transform manager; extra fingers are only tracked.
function routing(check) {
    const s = setup();
    const {window, pointer, inner, events, outerInputs} = s;

    // a plain manager without arena options keeps the original behavior
    const plain = [];
    const plainMc = new s.Hammer.Manager(s.outer, {
        inputClass: s.Hammer.PointerEventInput, recognizers: []
    });
    plainMc.add(new s.Hammer.Pan({threshold: 0, event: 'plainpan'}));
    plainMc.on('plainpanstart plainpan', e => plain.push(e.type));

    // --- first finger: nearest drag manager recognizes, parent does not
    pointer(inner, 'pointerdown', 1, 0, 0);
    pointer(window, 'pointermove', 1, 20, 0);
    check(has(events, 'inner', 'panstart'), 'drag manager starts panning on the first finger');
    check(events.filter(([n]) => n === 'outer').length === 0,
        'transform parent stays silent on the bubbled pointerdown');
    check(!s.outerMc.session.prevInput,
        'parent manager never processed the bubbled event through its input');
    check(plain.length > 0, 'manager without arena options keeps the original behavior');

    // --- second finger migrates the started drag to the transform manager
    pointer(inner, 'pointerdown', 2, 120, 0);
    check(ofType(events, 'inner', 'pancancel').length === 1,
        'previous owner receives exactly one cancel after panstart');
    check(outerInputs.length >= 2, 'new owner is seeded with both pointers');
    check(outerInputs[0].scale === 1 && outerInputs[0].rotation === 0,
        'first input at the new owner has scale 1 and rotation 0');

    const innerEventsBefore = events.filter(([n]) => n === 'inner').length;
    pointer(window, 'pointermove', 2, 220, 0);
    check(has(events, 'outer', 'pinchstart'), 'transform manager starts pinch after migration');
    const scaleTwo = ofType(events, 'outer', 'pinch').some(([, , e]) => e.scale === 2);
    check(scaleTwo, 'pinch scale is based on the takeover positions (scale 2)');
    check(events.filter(([n]) => n === 'inner').length === innerEventsBefore,
        'old owner receives no further events after migration');

    // rotation flows through the original rotate recognizer
    pointer(window, 'pointermove', 2, 120, 80);
    check(ofType(events, 'outer', 'rotate').some(([, , e]) => e.rotation !== 0),
        'rotate recognizes from the takeover baseline');

    // --- third finger is only tracked and does not join the transform
    const outerEventsBefore = events.filter(([n]) => n === 'outer').length;
    pointer(inner, 'pointerdown', 3, 500, 0);
    pointer(window, 'pointermove', 3, 900, 0);
    check(events.filter(([n]) => n === 'outer').length === outerEventsBefore,
        'third finger does not participate in the transform');
    pointer(window, 'pointerup', 3, 900, 0);

    // --- lifting one transform finger ends the transform; the remaining
    // finger cannot immediately become a new drag
    pointer(window, 'pointerup', 2, 120, 80);
    check(has(events, 'outer', 'pinchend'), 'transform ends when one of the two fingers lifts');
    const innerBeforeResidual = events.filter(([n]) => n === 'inner').length;
    pointer(window, 'pointermove', 1, 60, 0);
    check(events.filter(([n]) => n === 'inner').length === innerBeforeResidual,
        'remaining finger does not turn into a new drag');
    pointer(inner, 'pointerdown', 4, 10, 0);
    pointer(window, 'pointermove', 4, 90, 0);
    check(events.filter(([n]) => n === 'inner').length === innerBeforeResidual,
        'no new owner is selected while the group is still down');
    pointer(window, 'pointerup', 1, 60, 0);
    pointer(window, 'pointerup', 4, 90, 0);

    // --- after the whole group lifted, control selection works again
    pointer(inner, 'pointerdown', 5, 0, 0);
    pointer(window, 'pointermove', 5, 30, 0);
    check(ofType(events, 'inner', 'panstart').length === 2,
        'next group drags normally after the previous group drained');
    pointer(window, 'pointerup', 5, 30, 0);
    plainMc.destroy();
    s.innerMc.destroy();
    s.outerMc.destroy();

    // --- second finger without a common transform ancestor: owner unchanged
    const s2 = setup();
    s2.pointer(s2.inner, 'pointerdown', 1, 0, 0);
    s2.pointer(s2.window, 'pointermove', 1, 20, 0);
    check(has(s2.events, 'inner', 'panstart'), 'second setup: pan started');
    s2.pointer(s2.window.document.body, 'pointerdown', 2, 400, 0);
    s2.pointer(s2.window, 'pointermove', 1, 50, 0);
    check(!has(s2.events, 'inner', 'pancancel') && s2.events.filter(([n]) => n === 'outer').length === 0,
        'second finger without common transform leaves the owner unchanged');
    check(ofType(s2.events, 'inner', 'pan').some(([, , e]) => e.deltaX === 50),
        'original owner keeps panning with the first finger');
    s2.pointer(s2.window, 'pointerup', 2, 400, 0);
    s2.pointer(s2.window, 'pointerup', 1, 50, 0);
    check(has(s2.events, 'inner', 'panend'), 'drag ends normally');
    s2.innerMc.destroy();
    s2.outerMc.destroy();
}

// participating pointers are captured on the owner element; migration releases
// and re-captures; stale lost notifications are ignored; a true loss cancels.
function capture(check) {
    const s = setup();
    const {window, pointer, inner, outer, events} = s;
    const capLog = [];
    mockCapture(inner, capLog, 'inner');
    mockCapture(outer, capLog, 'outer');

    pointer(inner, 'pointerdown', 1, 0, 0);
    check(capLog.length === 1 && capLog[0].join() === 'inner,set,1',
        'first finger is captured on the drag owner element');

    pointer(window, 'pointermove', 1, 20, 0);
    pointer(inner, 'pointerdown', 2, 120, 0);
    check(capLog[1].join() === 'inner,release,1' &&
        capLog[2].join() === 'outer,set,1' && capLog[3].join() === 'outer,set,2',
        'migration releases the old capture and captures both pointers on the new owner');

    // delayed stale lost on the old element (bubbles through the new owner)
    pointer(inner, 'lostpointercapture', 1, 0, 0);
    pointer(window, 'pointermove', 2, 220, 0);
    check(has(events, 'outer', 'pinch') && !has(events, 'outer', 'pinchcancel'),
        'stale lost on the old element does not cancel the new owner');

    // true loss: the current holder loses a participating pointer
    pointer(outer, 'lostpointercapture', 1, 0, 0);
    check(ofType(events, 'outer', 'pinchcancel').length === 1,
        'true capture loss cancels the group once');
    check(capLog.some(entry => entry.join() === 'outer,release,2'),
        'remaining captures are released on cancel');

    const eventsBeforeIsolation = events.length;
    pointer(window, 'pointermove', 2, 300, 0);
    check(events.length === eventsBeforeIsolation,
        'pointers of a cancelled group stay isolated');
    pointer(window, 'pointerup', 1, 0, 0);
    pointer(window, 'pointerup', 2, 300, 0);

    // next group works and captures again
    pointer(inner, 'pointerdown', 5, 0, 0);
    check(capLog[capLog.length - 1].join() === 'inner,set,5',
        'next group captures on the owner element again');
    pointer(window, 'pointermove', 5, 30, 0);
    check(has(events, 'inner', 'panstart'), 'next group drags after the cancelled group drained');
    pointer(window, 'pointerup', 5, 30, 0);
    check(has(events, 'inner', 'panend'), 'pan ended before the automatic release');

    // automatic release after a normal pointerup must not add a cancel
    const cancelsBeforeLost = ofType(events, 'inner', 'pancancel').length;
    pointer(inner, 'lostpointercapture', 5, 30, 0);
    check(ofType(events, 'inner', 'pancancel').length === cancelsBeforeLost,
        'lost after a normal pointerup does not trigger a compensating cancel');
    s.innerMc.destroy();
    s.outerMc.destroy();

    // --- capture API present but throwing: group cancels, API is still used next time
    const s2 = setup();
    s2.inner.setPointerCapture = () => { throw new Error('denied'); };
    s2.pointer(s2.inner, 'pointerdown', 1, 0, 0);
    s2.pointer(s2.window, 'pointermove', 1, 50, 0);
    check(s2.events.length === 0, 'capture exception cancels the group before recognition');
    s2.pointer(s2.window, 'pointerup', 1, 50, 0);

    let calls = 0;
    s2.inner.setPointerCapture = () => { calls++; };
    s2.pointer(s2.inner, 'pointerdown', 2, 0, 0);
    check(calls === 1, 'a throwing capture call is not treated as missing capture support');
    s2.pointer(s2.window, 'pointermove', 2, 40, 0);
    check(has(s2.events, 'inner', 'panstart'), 'next group drags normally after a capture exception');
    s2.pointer(s2.window, 'pointerup', 2, 40, 0);
    s2.innerMc.destroy();
    s2.outerMc.destroy();
}

// pointercancel, owner destroy and destroy-inside-callback cancel the group
// once; destroyed managers are never notified again; the next group recovers.
function lifecycle(check) {
    // --- pointercancel of a participating pointer cancels the whole group
    const s = setup();
    s.pointer(s.inner, 'pointerdown', 1, 0, 0);
    s.pointer(s.window, 'pointermove', 1, 20, 0);
    s.pointer(s.inner, 'pointerdown', 2, 120, 0);
    s.pointer(s.window, 'pointermove', 2, 220, 0);
    check(has(s.events, 'outer', 'pinchstart'), 'transform running before pointercancel');
    s.pointer(s.window, 'pointercancel', 2, 220, 0);
    check(ofType(s.events, 'outer', 'pinchcancel').length === 1,
        'pointercancel cancels the started recognizers once');
    const beforeIsolation = s.events.length;
    s.pointer(s.window, 'pointermove', 1, 60, 0);
    s.pointer(s.inner, 'pointerdown', 3, 10, 0);
    s.pointer(s.window, 'pointermove', 3, 90, 0);
    check(s.events.length === beforeIsolation,
        'remaining and joining pointers stay isolated until the group drains');
    s.pointer(s.window, 'pointerup', 1, 60, 0);
    s.pointer(s.window, 'pointerup', 3, 90, 0);
    s.pointer(s.inner, 'pointerdown', 4, 0, 0);
    s.pointer(s.window, 'pointermove', 4, 30, 0);
    check(has(s.events, 'inner', 'panstart'), 'next group drags after pointercancel drained');
    s.pointer(s.window, 'pointerup', 4, 30, 0);
    s.innerMc.destroy();
    s.outerMc.destroy();

    // --- a cancel callback that destroys the new owner stops the migration
    const s2 = setup();
    s2.innerMc.on('pancancel', () => { s2.outerMc.destroy(); });
    s2.pointer(s2.inner, 'pointerdown', 1, 0, 0);
    s2.pointer(s2.window, 'pointermove', 1, 20, 0);
    let threw = null;
    try {
        s2.pointer(s2.inner, 'pointerdown', 2, 120, 0);
    } catch (error) {
        threw = error;
    }
    check(!threw, 'migration survives a cancel callback that destroys the new owner');
    check(s2.outerMc.input === null, 'new owner was destroyed inside the cancel callback');
    const beforeDestroyIsolation = s2.events.length;
    s2.pointer(s2.window, 'pointermove', 1, 40, 0);
    s2.pointer(s2.window, 'pointermove', 2, 220, 0);
    check(s2.events.length === beforeDestroyIsolation,
        'no further notifications after a mid-migration destroy, group not handed to a parent');
    s2.pointer(s2.window, 'pointerup', 1, 40, 0);
    s2.pointer(s2.window, 'pointerup', 2, 220, 0);
    s2.pointer(s2.inner, 'pointerdown', 3, 0, 0);
    s2.pointer(s2.window, 'pointermove', 3, 30, 0);
    check(ofType(s2.events, 'inner', 'panstart').length === 2,
        'next group drags after destroy-during-cancel drained');
    s2.pointer(s2.window, 'pointerup', 3, 30, 0);
    s2.innerMc.destroy();

    // --- destroying the owner directly cancels the group; a fresh manager recovers
    const s3 = setup();
    s3.pointer(s3.inner, 'pointerdown', 1, 0, 0);
    s3.pointer(s3.window, 'pointermove', 1, 20, 0);
    check(has(s3.events, 'inner', 'panstart'), 'third setup: pan started');
    s3.innerMc.destroy();
    const beforeOwnerDestroy = s3.events.length;
    s3.pointer(s3.window, 'pointermove', 1, 40, 0);
    check(s3.events.length === beforeOwnerDestroy,
        'destroyed owner receives no further notifications');
    s3.pointer(s3.window, 'pointerup', 1, 40, 0);

    const innerMc2 = new s3.Hammer.Manager(s3.inner, {
        inputClass: s3.Hammer.PointerEventInput,
        pointerArena: s3.arena,
        pointerRole: 'drag',
        recognizers: []
    });
    innerMc2.add(new s3.Hammer.Pan({threshold: 0}));
    let restarted = false;
    innerMc2.on('panstart', () => { restarted = true; });
    s3.pointer(s3.inner, 'pointerdown', 2, 0, 0);
    s3.pointer(s3.window, 'pointermove', 2, 30, 0);
    check(restarted, 'next group drags after the owner was destroyed');
    s3.pointer(s3.window, 'pointerup', 2, 30, 0);
    innerMc2.destroy();
    s3.outerMc.destroy();
}

module.exports = {routing, capture, lifecycle};
