import test from 'node:test';
import assert from 'node:assert/strict';
import {createDOM} from '../task_support/dom.mjs';

const window = createDOM();
const {default: DateRangePicker} = await import('../js/DateRangePicker.js');

const fmt = 'yyyy-mm-dd';
const MIN = '2024-01-01';
const MAX = '2024-12-31';

function makeRange(options = {}, values = []) {
  const el = document.createElement('div');
  el.innerHTML = `<input value="${values[0] || ''}"><input value="${values[1] || ''}">`;
  document.body.append(el);
  const range = new DateRangePicker(el, {
    format: fmt,
    minDate: MIN,
    maxDate: MAX,
    defaultViewDate: '2024-03-01',
    ...options,
  });
  const [input0, input1] = el.querySelectorAll('input');
  return {
    el,
    range,
    input0,
    input1,
    dp0: range.datepickers[0],
    dp1: range.datepickers[1],
  };
}

function cleanup(ctx) {
  ctx.range.destroy();
  ctx.el.remove();
}

function timeValueOf(dateStr) {
  const [year, month, day] = dateStr.split('-').map(Number);
  return new Date(year, month - 1, day).getTime();
}

function dayCell(datepicker, dateStr) {
  return datepicker.picker.element.querySelector(`.day[data-date="${timeValueOf(dateStr)}"]`);
}

function keydown(input, key) {
  input.dispatchEvent(new window.KeyboardEvent('keydown', {key, bubbles: true, cancelable: true}));
}

function click(el) {
  el.dispatchEvent(new window.MouseEvent('click', {bubbles: true, cancelable: true}));
}

test('invalid rangeSpan config throws TypeError', () => {
  const badSpans = [
    {min: -1, max: 5},
    {min: 2, max: -1},
    {min: 2.5, max: 5},
    {min: 2, max: 5.5},
    {min: 6, max: 5},
    {min: 2},
    {max: 5},
    {min: '2', max: 5},
    5,
    'span',
    [],
  ];
  for (const rangeSpan of badSpans) {
    assert.throws(
      () => makeRange({rangeSpan}),
      TypeError,
      `rangeSpan=${JSON.stringify(rangeSpan)} should throw`
    );
  }
  // finite minDate/maxDate are required
  assert.throws(() => makeRange({rangeSpan: {min: 1, max: 2}, minDate: null}), TypeError);
  assert.throws(() => makeRange({rangeSpan: {min: 1, max: 2}, maxDate: null}), TypeError);
  assert.throws(() => makeRange({rangeSpan: {min: 1, max: 2}, maxDate: undefined}), TypeError);
  // only pickLevel: 0 is supported
  assert.throws(() => makeRange({rangeSpan: {min: 1, max: 2}, pickLevel: 1}), TypeError);
  assert.throws(() => makeRange({rangeSpan: {min: 1, max: 2}, pickLevel: 2}), TypeError);
  // invalid rangeSpan passed to setOptions throws as well
  const ctx = makeRange({rangeSpan: {min: 1, max: 2}});
  assert.throws(() => ctx.range.setOptions({rangeSpan: {min: 4, max: 3}}), TypeError);
  assert.throws(() => ctx.range.setOptions({rangeSpan: {min: 1, max: 2}, pickLevel: 1}), TypeError);
  cleanup(ctx);

  // valid config works; null/omitted means the mode is not configured
  const ok = makeRange({rangeSpan: {min: 2, max: 5}});
  assert.deepEqual(ok.range.rangeSpan, {min: 2, max: 5});
  cleanup(ok);
  const noSpan = makeRange({rangeSpan: null});
  assert.equal(noSpan.range.rangeSpan, undefined);
  cleanup(noSpan);
});

test('setDates treats the given dates as a complete range', () => {
  const ctx = makeRange({rangeSpan: {min: 2, max: 5}});
  const {range, input0, input1} = ctx;

  range.setDates('2024-03-10', '2024-03-13'); // span 3
  assert.deepEqual(range.getDates(fmt), ['2024-03-10', '2024-03-13']);
  assert.equal(input0.value, '2024-03-10');
  assert.equal(input1.value, '2024-03-13');

  // span too large → both kept
  range.setDates('2024-04-01', '2024-04-30');
  assert.deepEqual(range.getDates(fmt), ['2024-03-10', '2024-03-13']);

  // span too small → both kept
  range.setDates('2024-04-01', '2024-04-02');
  assert.deepEqual(range.getDates(fmt), ['2024-03-10', '2024-03-13']);

  // start after end → kept, no start/end swapping like the default mode
  range.setDates('2024-04-10', '2024-04-05');
  assert.deepEqual(range.getDates(fmt), ['2024-03-10', '2024-03-13']);

  // unparsable side → both kept
  range.setDates('foo', '2024-04-05');
  assert.deepEqual(range.getDates(fmt), ['2024-03-10', '2024-03-13']);

  // outside minDate/maxDate → both kept
  range.setDates('2023-12-30', '2024-01-02');
  assert.deepEqual(range.getDates(fmt), ['2024-03-10', '2024-03-13']);

  // valid pair given as Date/time value → replaced together
  range.setDates(new Date(2024, 3, 1), new Date(2024, 3, 5).getTime());
  assert.deepEqual(range.getDates(fmt), ['2024-04-01', '2024-04-05']);

  // an explicit clear on either side clears both
  range.setDates({clear: true}, '2024-05-01');
  assert.deepEqual(range.getDates(fmt), [undefined, undefined]);
  assert.equal(input0.value, '');
  assert.equal(input1.value, '');
  cleanup(ctx);
});

test('editing one side projects the counterpart', () => {
  const ctx = makeRange({rangeSpan: {min: 2, max: 4}});
  const {range, dp0, dp1} = ctx;

  // no original counterpart → the earliest feasible day
  dp0.setDate('2024-03-10');
  assert.deepEqual(range.getDates(fmt), ['2024-03-10', '2024-03-12']);

  // the original counterpart is kept while it stays feasible
  dp1.setDate('2024-03-14');
  assert.deepEqual(range.getDates(fmt), ['2024-03-10', '2024-03-14']);

  // old counterpart out of the span window → the nearest available day
  dp0.setDate('2024-03-20'); // end window: 03-22..03-24, old end 03-14
  assert.deepEqual(range.getDates(fmt), ['2024-03-20', '2024-03-22']);

  // a candidate beyond the current end stays on the edited side (no swap)
  dp0.setDate('2024-04-10');
  assert.deepEqual(range.getDates(fmt), ['2024-04-10', '2024-04-12']);

  // editing the end side projects the start side
  dp1.setDate('2024-04-25'); // start window: 04-21..04-23, old start 04-10
  assert.deepEqual(range.getDates(fmt), ['2024-04-21', '2024-04-25']);
  cleanup(ctx);
});

test('counterpart projection prefers the earlier day on a tie', () => {
  const ctx = makeRange({rangeSpan: {min: 2, max: 4}});
  const {range} = ctx;
  range.setDates('2024-03-20', '2024-03-23');
  assert.deepEqual(range.getDates(fmt), ['2024-03-20', '2024-03-23']);

  // disabling the current end leaves 03-22 and 03-24, both 1 calendar day
  // away from the old end 03-23 → the earlier one wins
  range.setOptions({datesDisabled: ['2024-03-23']});
  assert.deepEqual(range.getDates(fmt), ['2024-03-20', '2024-03-22']);
  cleanup(ctx);
});

test('setOptions re-solves the selection and can clear it', () => {
  const ctx = makeRange({rangeSpan: {min: 2, max: 5}});
  const {range} = ctx;
  range.setDates('2024-03-10', '2024-03-14'); // span 4

  // shrinking the span repairs the end to the nearest feasible day
  range.setOptions({rangeSpan: {min: 0, max: 2}});
  assert.deepEqual(range.getDates(fmt), ['2024-03-10', '2024-03-12']);

  // a start date left without any feasible range clears both sides
  range.setOptions({datesDisabled: ['2024-03-10']});
  assert.deepEqual(range.getDates(fmt), [undefined, undefined]);
  assert.equal(ctx.input0.value, '');
  assert.equal(ctx.input1.value, '');
  cleanup(ctx);
});

test('changeDate events fire after both sides became consistent', () => {
  const ctx = makeRange({rangeSpan: {min: 2, max: 5}});
  const {range, input0, input1} = ctx;
  const events = [];
  input0.addEventListener('changeDate', () => {
    events.push(['start', ...range.getDates(fmt), input0.value, input1.value]);
  });
  input1.addEventListener('changeDate', () => {
    events.push(['end', ...range.getDates(fmt), input0.value, input1.value]);
  });

  // both inputs and getDates() already reflect the complete new range
  // inside the callbacks; the start side fires first
  range.setDates('2024-03-10', '2024-03-13');
  assert.deepEqual(events, [
    ['start', '2024-03-10', '2024-03-13', '2024-03-10', '2024-03-13'],
    ['end', '2024-03-10', '2024-03-13', '2024-03-10', '2024-03-13'],
  ]);

  // only the changed side fires
  events.length = 0;
  range.datepickers[0].setDate('2024-03-11'); // end 03-13 stays feasible
  assert.deepEqual(range.getDates(fmt), ['2024-03-11', '2024-03-13']);
  assert.deepEqual(events, [
    ['start', '2024-03-11', '2024-03-13', '2024-03-11', '2024-03-13'],
  ]);

  // no event on rejection
  events.length = 0;
  range.setDates('2024-05-01', '2024-05-20');
  assert.deepEqual(events, []);

  // no event when nothing changes
  range.setDates('2024-03-11', '2024-03-13');
  assert.deepEqual(events, []);

  // clearing one side clears both and fires on both, start side first
  range.datepickers[1].setDate({clear: true});
  assert.deepEqual(range.getDates(fmt), [undefined, undefined]);
  assert.deepEqual(events, [
    ['start', undefined, undefined, '', ''],
    ['end', undefined, undefined, '', ''],
  ]);
  cleanup(ctx);
});

test('span is counted in calendar days across DST transitions', () => {
  // sanity check: the test timezone (America/New_York) really has 23/25-hour
  // days on 2024-03-10 and 2024-11-03
  assert.notEqual(new Date(2024, 2, 11) - new Date(2024, 2, 9), 2 * 86400000);
  assert.notEqual(new Date(2024, 10, 4) - new Date(2024, 10, 2), 2 * 86400000);

  const ctx = makeRange({rangeSpan: {min: 2, max: 2}});
  const {range, dp0} = ctx;

  // 2024-03-09 → 2024-03-11 is 2 calendar days (47 hours) across the
  // spring-forward day
  range.setDates('2024-03-09', '2024-03-11');
  assert.deepEqual(range.getDates(fmt), ['2024-03-09', '2024-03-11']);

  // 2024-11-02 → 2024-11-04 is 2 calendar days (49 hours) across the
  // fall-back day
  range.setDates('2024-11-02', '2024-11-04');
  assert.deepEqual(range.getDates(fmt), ['2024-11-02', '2024-11-04']);

  // 3 calendar days across the spring-forward day exceeds max: 2 → kept
  range.setDates('2024-03-09', '2024-03-12');
  assert.deepEqual(range.getDates(fmt), ['2024-11-02', '2024-11-04']);

  // single-side edit across the spring-forward day: the earliest feasible
  // counterpart of 2024-03-09 with min = max = 2 is 2024-03-11
  range.setDates({clear: true}, {clear: true});
  dp0.setDate('2024-03-09');
  assert.deepEqual(range.getDates(fmt), ['2024-03-09', '2024-03-11']);
  cleanup(ctx);
});

test('beforeShowDay return forms that mean disabled', () => {
  const ctx = makeRange({
    rangeSpan: {min: 1, max: 3},
    beforeShowDay: (date) => {
      if (date.getMonth() !== 2) {
        return undefined;
      }
      switch (date.getDate()) {
        case 5: return false;
        case 6: return {enabled: false};
        case 7: return {classes: 'disabled'};
        case 8: return 'disabled';
        case 9: return {classes: 'notdisabled'};
        case 10: return {classes: 'highlight'};
      }
    },
  });
  const {range, dp0} = ctx;
  dp0.setFocusedDate('2024-03-15', true);
  const cell = day => dayCell(dp0, `2024-03-${String(day).padStart(2, '0')}`);

  for (const day of [5, 6, 7, 8]) {
    assert.ok(cell(day).classList.contains('disabled'), `2024-03-0${day} should be disabled`);
  }
  // other return forms keep their original display-only semantics
  assert.ok(!cell(9).classList.contains('disabled'));
  assert.ok(cell(9).classList.contains('notdisabled'));
  assert.ok(!cell(10).classList.contains('disabled'));
  assert.ok(cell(10).classList.contains('highlight'));

  // a disabled candidate is rejected as part of a pair...
  range.setDates('2024-03-05', '2024-03-07');
  assert.deepEqual(range.getDates(fmt), [undefined, undefined]);
  // ...and as a single-side edit
  dp0.setDate('2024-03-06');
  assert.deepEqual(range.getDates(fmt), [undefined, undefined]);

  // display-only return forms stay selectable
  range.setDates('2024-03-09', '2024-03-10');
  assert.deepEqual(range.getDates(fmt), ['2024-03-09', '2024-03-10']);
  cleanup(ctx);
});

test('disabled days inside the range do not constrain it', () => {
  const ctx = makeRange({rangeSpan: {min: 2, max: 5}, datesDisabled: ['2024-03-12']});
  const {range} = ctx;
  // 2024-03-12 is inside the range, but only the two ends are constrained
  range.setDates('2024-03-10', '2024-03-13');
  assert.deepEqual(range.getDates(fmt), ['2024-03-10', '2024-03-13']);
  cleanup(ctx);
});

test('day cells of a fully disabled month are all disabled', () => {
  const ctx = makeRange({
    rangeSpan: {min: 1, max: 3},
    datesDisabled: date => date.getMonth() === 2, // whole March 2024
  });
  const {dp0} = ctx;
  dp0.setFocusedDate('2024-03-15', true);
  const marchCells = [...dp0.picker.element.querySelectorAll('.day')]
    .filter(el => !el.classList.contains('prev') && !el.classList.contains('next'));
  assert.equal(marchCells.length, 31);
  assert.ok(marchCells.every(el => el.classList.contains('disabled')));
  cleanup(ctx);
});

test('keyboard navigation crosses a fully disabled month', () => {
  const ctx = makeRange({
    rangeSpan: {min: 1, max: 3},
    datesDisabled: date => date.getMonth() === 2, // whole March 2024
  });
  const {range, dp0, input0} = ctx;
  dp0.show();

  // ArrowRight from 02-29 must not stop at the unrendered disabled days of
  // March nor lose the reachable days behind them
  dp0.setFocusedDate('2024-02-29', true);
  keydown(input0, 'ArrowRight');
  assert.equal(dp0.getFocusedDate(fmt), '2024-04-01');

  // moving the focus does not change the selection
  assert.deepEqual(range.getDates(fmt), [undefined, undefined]);

  // ArrowDown tries the day 7 days ahead first
  keydown(input0, 'ArrowDown');
  assert.equal(dp0.getFocusedDate(fmt), '2024-04-08');

  // ArrowLeft crosses the disabled month backwards (02-29 has no feasible
  // counterpart because 03-01..03-03 are disabled, so 02-28 is next)
  dp0.setFocusedDate('2024-04-01', true);
  keydown(input0, 'ArrowLeft');
  assert.equal(dp0.getFocusedDate(fmt), '2024-02-28');

  // ...and ArrowRight finds 04-01 again from there
  keydown(input0, 'ArrowRight');
  assert.equal(dp0.getFocusedDate(fmt), '2024-04-01');

  // no reachable day before crossing maxDate → the focus stays
  dp0.setFocusedDate('2024-12-30', true);
  keydown(input0, 'ArrowRight');
  assert.equal(dp0.getFocusedDate(fmt), '2024-12-30');
  cleanup(ctx);
});

test('keyboard Enter and mouse click commit the same range', () => {
  const viaClick = makeRange({rangeSpan: {min: 2, max: 5}});
  const viaKeys = makeRange({rangeSpan: {min: 2, max: 5}});

  // click the 2024-03-10 cell of the start-side calendar
  viaClick.dp0.show();
  viaClick.dp0.setFocusedDate('2024-03-10', true);
  click(dayCell(viaClick.dp0, '2024-03-10'));
  assert.deepEqual(viaClick.range.getDates(fmt), ['2024-03-10', '2024-03-12']);

  // press Enter on the focused 2024-03-10 of the start-side calendar
  viaKeys.dp0.show();
  viaKeys.dp0.setFocusedDate('2024-03-10', true);
  keydown(viaKeys.input0, 'Enter');
  assert.deepEqual(viaKeys.range.getDates(fmt), ['2024-03-10', '2024-03-12']);

  assert.equal(viaClick.input0.value, viaKeys.input0.value);
  assert.equal(viaClick.input1.value, viaKeys.input1.value);

  // a day without a feasible counterpart is disabled for the mouse...
  viaClick.dp0.setFocusedDate('2024-12-15', true);
  const newYearsEve = dayCell(viaClick.dp0, '2024-12-31');
  assert.ok(newYearsEve.classList.contains('disabled'));
  click(newYearsEve);
  assert.deepEqual(viaClick.range.getDates(fmt), ['2024-03-10', '2024-03-12']);

  // ...and inert for the keyboard
  viaKeys.dp0.setFocusedDate('2024-12-31', true);
  keydown(viaKeys.input0, 'Enter');
  assert.deepEqual(viaKeys.range.getDates(fmt), ['2024-03-10', '2024-03-12']);

  cleanup(viaClick);
  cleanup(viaKeys);
});

test('editing the input and calling update() follows the same rules', () => {
  const ctx = makeRange({rangeSpan: {min: 2, max: 4}});
  const {range, dp0, dp1, input0, input1} = ctx;
  range.setDates('2024-03-10', '2024-03-13');

  input0.value = '2024-03-18';
  dp0.update();
  // end window 03-20..03-22; old end 03-13 → the nearest day 03-20
  assert.deepEqual(range.getDates(fmt), ['2024-03-18', '2024-03-20']);
  assert.equal(input1.value, '2024-03-20');

  // a candidate without a feasible counterpart leaves everything untouched,
  // including the typed text
  input0.value = '2024-12-31';
  dp0.update();
  assert.deepEqual(range.getDates(fmt), ['2024-03-18', '2024-03-20']);
  assert.equal(input0.value, '2024-12-31');

  // emptying either input clears both sides
  input1.value = '';
  dp1.update();
  assert.deepEqual(range.getDates(fmt), [undefined, undefined]);
  assert.equal(input0.value, '');
  assert.equal(input1.value, '');
  cleanup(ctx);
});

test('setOptions moves the focus to a reachable day', () => {
  const ctx = makeRange({rangeSpan: {min: 1, max: 3}});
  const {range, dp0} = ctx;
  dp0.show();
  // disabling the whole month of the focused date moves the focus to the
  // closest reachable day (02-29 itself has no feasible counterpart)
  range.setOptions({datesDisabled: date => date.getMonth() === 2});
  assert.equal(dp0.getFocusedDate(fmt), '2024-02-28');
  cleanup(ctx);
});

test('Enter produces no selection when no reachable day exists', () => {
  const ctx = makeRange({rangeSpan: {min: 1, max: 3}});
  const {range, dp0, input0} = ctx;
  range.setDates('2024-03-10', '2024-03-12');

  range.setOptions({datesDisabled: () => true});
  assert.deepEqual(range.getDates(fmt), [undefined, undefined]);

  dp0.show();
  const focused = dp0.getFocusedDate(fmt);
  keydown(input0, 'ArrowRight');
  assert.equal(dp0.getFocusedDate(fmt), focused); // focus cannot move
  keydown(input0, 'Enter');
  assert.deepEqual(range.getDates(fmt), [undefined, undefined]);
  cleanup(ctx);
});

test('initial input values are kept only as a valid whole range', () => {
  const valid = makeRange({rangeSpan: {min: 2, max: 5}}, ['2024-03-10', '2024-03-13']);
  assert.deepEqual(valid.range.getDates(fmt), ['2024-03-10', '2024-03-13']);
  cleanup(valid);

  const tooLong = makeRange({rangeSpan: {min: 2, max: 5}}, ['2024-03-10', '2024-03-20']);
  assert.deepEqual(tooLong.range.getDates(fmt), [undefined, undefined]);
  assert.equal(tooLong.input0.value, '');
  assert.equal(tooLong.input1.value, '');
  cleanup(tooLong);

  const oneSided = makeRange({rangeSpan: {min: 2, max: 5}}, ['2024-03-10', '']);
  assert.deepEqual(oneSided.range.getDates(fmt), [undefined, undefined]);
  cleanup(oneSided);
});

test('default behavior is unchanged without rangeSpan', () => {
  const ctx = makeRange({});
  const {range} = ctx;
  range.setDates('2024-01-30', '2024-02-03');
  assert.deepEqual(range.getDates(fmt), ['2024-01-30', '2024-02-03']);
  // the default mode still swaps start/end to accept an out-of-order edit
  range.datepickers[0].setDate('2024-02-08');
  assert.deepEqual(range.getDates(fmt), ['2024-02-03', '2024-02-08']);
  cleanup(ctx);
});
