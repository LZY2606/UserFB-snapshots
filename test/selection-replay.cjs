/**
 * selection-replay.cjs
 *
 * Verification of frozen selection views and replay-equivalent live state.
 * Exports three async-capable groups consumed by task_support/run-target.cjs:
 *
 *   projection  - snapshot logical lines, wrapping, wide characters,
 *                 copy semantics, lossless repeated resizing
 *   live_state  - the hidden live terminal stays equivalent to a control
 *                 terminal that never entered selection
 *   lifecycle   - entering/leaving selection, background output, alt screen,
 *                 scrollback, partial control sequences
 *
 * Every group receives {Terminal, makeTerminal, document, window, check}
 * and performs assertions on real Terminal instances.
 */

'use strict';

const view = require('../src/selection-view.js');

function screenText(term, start) {
  return term.lines.slice(start || 0, (start || 0) + term.rows)
    .map(function(line) { return line.map(function(c) { return c[1]; }).join(''); });
}

function liveText(term) {
  return term.lines.map(function(line) {
    return line.map(function(c) { return c[1]; }).join('');
  });
}

function liveAttrs(term) {
  return term.lines.map(function(line) {
    return line.map(function(c) { return c[0]; });
  });
}

function snapshotAttrs(view0) {
  return view0.snapshot.logical.map(function(row) {
    return row.chars.map(function(c) { return [c.attr, c.ch]; });
  });
}

function projectionText(view0) {
  return view0.proj.map(function(row) {
    return row.map(function(c) { return c[1]; }).join('');
  });
}

// --------------------------------------------------------------------------
// projection
// --------------------------------------------------------------------------

exports.projection = function(env) {
  const check = env.check;
  const makeTerminal = env.makeTerminal;

  // Soft wrap: "abＡcdEF" at 6 cols wraps after the 6th cell; joining the
  // soft-wrapped rows copies without a newline, wide cells intact.
  const soft = makeTerminal({cols: 6, rows: 4});
  soft.write('abＡcdEF');
  check.equal(soft.lines[0][2][1], 'Ａ');
  soft.enterSelect();
  check.equal(soft._selection.snapshot.logical[0].chars.length > 0, true);
  soft.selectText(2, 1, 0, 1);
  check.equal(soft.grabText(2, 1, 0, 1), 'ＡcdEF');

  // Hard break survives: explicit LF (with CR) forms separate logical rows.
  const hard = makeTerminal({cols: 6, rows: 4});
  hard.write('ab\r\ncd\nef');
  hard.enterSelect();
  const logical = hard._selection.snapshot.logical
    .map(function(r) { return r.chars.map(function(c) { return c.ch; }).join(''); });
  check.equal(logical[0], 'ab    ');
  check.equal(logical[1], 'cd    ');
  hard.selectText(0, 4, 0, 1);
  check.equal(hard.grabText(0, 4, 0, 1), 'ab\ncd');

  // Repeated narrow/widen starts from the snapshot content every time.
  const cycle = makeTerminal({cols: 6, rows: 4});
  cycle.write('abＡcdEF');
  cycle.enterSelect();
  cycle.selectText(2, 1, 0, 1);
  const expected = 'ＡcdEF';
  [5, 3, 7, 2, 4, 9].forEach(function(w) {
    cycle.resize(w, 4);
    check.equal(cycle.grabText(2, 1, 0, 1), expected, 'copy stable at ' + w);
  });
  cycle.resize(6, 4);
  check.equal(cycle.grabText(2, 1, 0, 1), expected);

  // Snapshot characters and attributes are untouched by projection/resize.
  const attrs = makeTerminal({cols: 6, rows: 4});
  attrs.write('\x1b[31mab\x1b[0mcd');
  attrs.enterSelect();
  const before = snapshotAttrs(attrs._selection);
  attrs.connect = null;
  attrs.resize(3, 4);
  attrs.resize(7, 4);
  check.deepEqual(snapshotAttrs(attrs._selection), before);
  attrs.selectText(0, 1, 0, 0);
  check.equal(attrs.grabText(0, 1, 0, 0), 'ab');
  check.deepEqual(snapshotAttrs(attrs._selection), before);

  // Wide character placement: never split; leftover layout column is not
  // copied. Only the wide-character ranges from term.js count as wide.
  const wide = makeTerminal({cols: 3, rows: 4});
  wide.write('aＡb');
  wide.enterSelect();
  const rows = wide._selection.proj.map(function(row) {
    return row.map(function(c) { return c[1]; }).join('');
  });
  check.equal(rows[0], 'aＡ ');
  check.equal(rows[1], 'b  ');
  // Ａ's trailing cell is not a separate copied character.
  const wideA = makeTerminal({cols: 3, rows: 4});
  wideA.write('aＡb');
  wideA.enterSelect();
  wideA.selectText(1, 1, 0, 0);
  check.equal(wideA.grabText(1, 1, 0, 0), 'Ａ');

  // Selecting the trailing half of a wide character expands to the whole
  // character, in both directions.
  const wideHalf = makeTerminal({cols: 6, rows: 4});
  wideHalf.write('abＡcd');
  wideHalf.enterSelect();
  wideHalf.selectText(3, 3, 0, 0);
  check.equal(wideHalf._selection.sel.start, 2);
  check.equal(wideHalf.grabText(3, 3, 0, 0), 'Ａ');
  const wideReverse = makeTerminal({cols: 6, rows: 4});
  wideReverse.write('abＡcd');
  wideReverse.enterSelect();
  wideReverse.selectText(3, 2, 0, 0);
  check.equal(wideReverse._selection.sel.start, 2);
  check.equal(wideReverse.grabText(3, 2, 0, 0), 'Ａ');

  // Frozen views require at least two columns.
  const narrow = makeTerminal({cols: 6, rows: 4});
  narrow.write('abc');
  narrow.enterSelect();
  narrow.resize(1, 4);
  check.equal(narrow._selection.cols, 2);

  // Pure projection helper: a wide character that would straddle the
  // margin moves whole to the next row; the unused column is padding.
  const rowsIn = [{chars: [
    {ch: 'a', attr: 0, wide: false, index: 0},
    {ch: 'b', attr: 0, wide: false, index: 1},
    {ch: 'Ａ', attr: 0, wide: true, index: 2},
    {ch: 'c', attr: 0, wide: false, index: 3}
  ], hard: true, start: 0, end: 4}];
  const projected = view.project(rowsIn, 3, 0);
  check.equal(projected.length, 2);
  check.equal(projected[0].length, 3);
  check.equal(projected[0][0][1], 'a');
  check.equal(projected[0][1][1], 'b');
  check.equal(projected[0][2][3], 3); // layout padding, not text
  check.equal(projected[0][2][2], null);
  check.equal(projected[1][0][1], 'Ａ');
  check.equal(projected[1][1][3], 2); // wide trailing cell
  check.equal(projected[1][2][1], 'c');
};

// --------------------------------------------------------------------------
// live_state
// --------------------------------------------------------------------------

exports.live_state = function(env) {
  const check = env.check;
  const makeTerminal = env.makeTerminal;

  function compare(control, selected, label) {
    check.equal(selected.cols, control.cols, label + ' cols');
    check.equal(selected.rows, control.rows, label + ' rows');
    check.equal(selected.x, control.x, label + ' x');
    check.equal(selected.y, control.y, label + ' y');
    check.equal(selected.ybase, control.ybase, label + ' ybase');
    check.equal(selected.ydisp, control.ydisp, label + ' ydisp');
    check.equal(selected.state, control.state, label + ' parser state');
    check.deepEqual(selected.params, control.params, label + ' params');
    check.equal(selected.currentParam, control.currentParam, label + ' currentParam');
    check.equal(selected.curAttr, control.curAttr, label + ' curAttr');
    check.equal(selected.scrollTop, control.scrollTop, label + ' scrollTop');
    check.equal(selected.scrollBottom, control.scrollBottom, label + ' scrollBottom');
    check.deepEqual(selected.tabs, control.tabs, label + ' tabs');
    check.deepEqual(liveAttrs(selected), liveAttrs(control), label + ' attrs');
    check.deepEqual(liveText(selected), liveText(control), label + ' lines');
    if (control.normal) {
      check.ok(selected.normal, label + ' normal');
      check.deepEqual(
        liveText({lines: selected.normal.lines, rows: selected.normal.lines.length}),
        liveText({lines: control.normal.lines, rows: control.normal.lines.length}),
        label + ' normal lines');
    }
  }

  // Partial CSI, completion, resize, wide output, another resize.
  const a = makeTerminal({cols: 6, rows: 4});
  const b = makeTerminal({cols: 6, rows: 4});
  a.write('ab');
  b.write('ab');
  b.enterSelect();
  b.write('\x1b[3');
  b.write('1mcd');
  b.resize(5, 3);
  b.write('ＡＢ');
  b.resize(4, 2);
  b.leaveSelect();
  a.write('\x1b[3');
  a.write('1mcd');
  a.resize(5, 3);
  a.write('ＡＢ');
  a.resize(4, 2);
  compare(a, b, 'partial-csi');

  // Alt screen toggling while selected: only live state advances.
  const c = makeTerminal({cols: 6, rows: 3});
  const d = makeTerminal({cols: 6, rows: 3});
  c.write('top');
  d.write('top');
  d.enterSelect();
  d.write('\x1b[?1049h\x1b[2Jhi\x1b[?1049l');
  d.leaveSelect();
  c.write('\x1b[?1049h\x1b[2Jhi\x1b[?1049l');
  compare(c, d, 'alt-screen');

  // Background writes do not alter the frozen snapshot's copy result.
  const e = makeTerminal({cols: 6, rows: 4});
  e.write('hello');
  e.enterSelect();
  e.selectText(0, 4, 0, 0);
  const before = e.grabText(0, 4, 0, 0);
  check.equal(before, 'hello');
  e.write('\x1b[2Jbye');
  check.equal(e.grabText(0, 4, 0, 0), before);
  check.equal(projectionText(e._selection).indexOf('bye'), -1);
};

// --------------------------------------------------------------------------
// lifecycle
// --------------------------------------------------------------------------

exports.lifecycle = function(env) {
  const check = env.check;
  const makeTerminal = env.makeTerminal;

  // Re-entering selection keeps the original snapshot.
  const t = makeTerminal({cols: 6, rows: 3});
  t.write('abc');
  t.enterSelect();
  t.write('X');
  const frozen = t._selection;
  t.enterSelect();
  check.equal(t._selection, frozen);
  t.leaveSelect();
  check.equal(t.lines[0][3][1], 'X');

  // leaveSelect without enterSelect is a no-op.
  const noop = makeTerminal({cols: 6, rows: 3});
  noop.write('abc');
  noop.leaveSelect();
  check.equal(noop.lines[0][2][1], 'c');
  check.equal(noop.selectMode, false);

  // Repeated enter/leave never drops or replays output.
  const replay = makeTerminal({cols: 6, rows: 3});
  replay.write('a');
  replay.enterSelect();
  replay.write('b');
  replay.enterSelect();
  replay.write('c');
  replay.leaveSelect();
  replay.write('d');
  replay.enterSelect();
  replay.write('e');
  replay.leaveSelect();
  check.equal(replay.lines[0].slice(0, 5).map(function(c) { return c[1]; }).join(''), 'abcde');

  // Scrollback: background output may trim live history, but the snapshot
  // stays browsable; exiting leaves only the real live history.
  const scroll = makeTerminal({cols: 6, rows: 3, scrollback: 8});
  for (let i = 0; i < 6; i++) scroll.write('L' + i + '\r\n');
  scroll.enterSelect();
  scroll.selectText(0, 1, 0, 0);
  const selected = scroll.grabText(0, 1, 0, 0);
  check.equal(selected, 'L0');
  scroll.scrollDisp(-10);
  check.equal(scroll.ydisp, 0);
  // Force live scrollback trimming while browsing.
  for (let i = 0; i < 30; i++) scroll.write('bg' + i + '\r\n');
  scroll.scrollDisp(10);
  check.equal(scroll.grabText(0, 1, 0, 0), 'L0');
  scroll.leaveSelect();
  check.equal(scroll.lines.length, scroll.ybase + scroll.rows);

  // Selection identity is logical, not physical: narrow/widen keeps the
  // same characters selected across scrollDisp.
  const ident = makeTerminal({cols: 6, rows: 4});
  ident.write('abＡcdEF');
  ident.enterSelect();
  ident.selectText(2, 1, 0, 1);
  const copy = ident.grabText(2, 1, 0, 1);
  ident.scrollDisp(-3);
  check.equal(ident.grabText(2, 1, 0, 1), copy);
  ident.resize(3, 4);
  check.equal(ident.grabText(2, 1, 0, 1), copy);
  ident.resize(6, 4);
  check.equal(ident.grabText(2, 1, 0, 1), copy);

  // Viewport top stays on the same logical content after resize.
  const anchor = makeTerminal({cols: 12, rows: 3, scrollback: 80});
  for (let i = 0; i < 20; i++) anchor.write('line' + i + '\r\n');
  anchor.enterSelect();
  anchor.scrollDisp(-6);
  const anchorCi = anchor._selection.topAnchor();
  anchor.resize(6, 3);
  check.equal(anchor._selection.topAnchor(), anchorCi);
  anchor.resize(12, 3);
  check.equal(anchor._selection.topAnchor(), anchorCi);

  // Cursor survives a rewrap: the character under the view cursor remains.
  const cursor = makeTerminal({cols: 6, rows: 4});
  cursor.write('abcdef');
  cursor.enterSelect();
  cursor.x = 4;
  cursor.y = 0;
  const point = cursor._selection.cursorPoint(4, 0);
  cursor.resize(3, 4);
  const coords = cursor._selection.cursorCoords(point);
  check.ok(coords.row >= 0);
  check.equal(cursor._selection.proj[coords.row][coords.x][2], point.ci);

  // Highlighter never writes back into snapshot attributes.
  const hi = makeTerminal({cols: 6, rows: 4});
  hi.write('\x1b[32mabc\x1b[0mdef');
  hi.enterSelect();
  const attrsBefore = snapshotAttrs(hi._selection);
  hi.selectText(0, 2, 0, 0);
  hi.grabText(0, 2, 0, 0);
  check.deepEqual(snapshotAttrs(hi._selection), attrsBefore);

  // Full setup -> selection -> live ops -> leave matches untouched terminal,
  // including final size and alt screen state.
  const m = makeTerminal({cols: 8, rows: 4, scrollback: 30});
  const n = makeTerminal({cols: 8, rows: 4, scrollback: 30});
  const script = [
    ['w', 'hello\r\nworld'],
    ['w', '\x1b[31m'],
    ['r', 5, 3],
    ['w', '\x1b[3'],
    ['w', '2mred'],
    ['w', '\x1b[?1049h'],
    ['r', 6, 2],
    ['w', '\x1b[2J'],
    ['w', '\x1b[?1049l'],
    ['r', 8, 4]
  ];
  n.enterSelect();
  script.forEach(function(step) {
    if (step[0] === 'w') { m.write(step[1]); n.write(step[1]); }
    else { m.resize(step[1], step[2]); n.resize(step[1], step[2]); }
  });
  n.leaveSelect();
  check.equal(n.cols, m.cols);
  check.equal(n.rows, m.rows);
  check.equal(n.ybase, m.ybase);
  check.deepEqual(liveText(n), liveText(m));
  check.deepEqual(liveAttrs(n), liveAttrs(m));
  check.equal(n.normal === null, m.normal === null);
};
