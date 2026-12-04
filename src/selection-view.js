/**
 * selection-view.js - frozen selection snapshots for term.js
 *
 * A selection session must keep the output that existed when selection was
 * entered, even while the live terminal keeps parsing writes, resizing and
 * scrolling.  This module owns that frozen state:
 *
 *   - the snapshot formed from the live physical buffer at entry,
 *   - the logical lines recovered from it by joining soft-wrapped physical
 *     rows (explicit LF keeps a hard break),
 *   - the projection of those logical lines onto the current frozen width,
 *   - viewport/selection state expressed in logical character offsets so
 *     resizing and scrolling never change which characters are selected.
 *
 * The projection always starts from the snapshot's logical lines: narrowing
 * and widening repeatedly is lossless.  A wide character is never split
 * across two rows; when only one column is left it moves to the next row
 * and the unused cell is rendering padding (it is not a text cell and never
 * appears in copied text).
 *
 * Cells use the term.js representation [attr, ch].  Internally projection
 * cells carry two extra, non-textual slots:
 *   cell[2] = logical character index (null for layout padding)
 *   cell[3] = 0 normal, 1 wide-character lead, 2 wide trailing cell,
 *             3 layout padding
 *
 * Works under CommonJS and as a plain browser script (attaches
 * `TerminalSelection` to the global object).
 */

;(function(root, factory) {
  if (typeof module !== 'undefined' && module.exports) {
    module.exports = factory();
  } else {
    root.TerminalSelection = factory();
  }
}).call(this, (function() {
  return this ||
    (typeof self !== 'undefined' ? self :
    (typeof window !== 'undefined' ? window : global));
}()), function() {

'use strict';

// Keep the exact double-width ranges used by term.js.
function isWide(ch) {
  if (ch <= '＀') return false;
  return (ch >= '！' && ch <= 'ﾾ')
      || (ch >= 'ￂ' && ch <= 'ￇ')
      || (ch >= 'ￊ' && ch <= 'ￏ')
      || (ch >= 'ￒ' && ch <= 'ￗ')
      || (ch >= 'ￚ' && ch <= 'ￜ')
      || (ch >= '￠' && ch <= '￦')
      || (ch >= '￨' && ch <= '￮');
}

function blankCell(defAttr) {
  return [defAttr, ' '];
}

/**
 * Create a frozen snapshot from physical buffer rows.
 *
 * `lines` are the live terminal's rows (arrays of [attr, ch]).
 * `cols` is the width the rows currently have.
 * `defAttr` is used for missing cells and padding.
 * `wide` defaults to this module's isWide.
 *
 * Rows whose `wrapped` flag is set were produced by the emulator's
 * automatic right-margin wrap and continue the previous logical line.
 * Everything else starts a new (hard) logical line.
 */
// A physical row continues the previous one only when the emulator
// recorded a soft wrap for it AND the previous row really reached the right
// margin. The second test discards stale markers left behind by erases.
function rowFull(line, cols, wide) {
  var last
    , prev;

  if (!line || cols < 1) return false;
  last = line[cols - 1];
  if (!last) return false;
  if (last[1] !== ' ') return true;
  if (cols >= 2) {
    prev = line[cols - 2];
    if (prev && wide(prev[1])) return true;
  }
  return false;
}

function createSnapshot(lines, cols, defAttr, wide) {
  wide = wide || isWide;
  defAttr = defAttr == null ? 0 : defAttr;
  if (cols < 1) cols = 1;

  var logical = []
    , phys = []
    , flat = 0
    , current = null
    , li = 0
    , r
    , c
    , line
    , cell
    , ch
    , attr
    , obj
    , ciAtCol
    , pendingWide
    , soft;

  for (r = 0; r < lines.length; r++) {
    line = lines[r];
    if (!line) line = [];

    soft = r > 0
      && !!line.wrapped
      && !!lines[r - 1]
      && rowFull(lines[r - 1], cols, wide);

    // `line.wrapped` marks a physical row produced by the emulator's
    // automatic right-margin wrap: it continues the previous physical row's
    // logical line. Any other row starts a new (hard) logical line.
    if (!soft) {
      current = {chars: [], start: flat, end: flat, hard: true};
      logical.push(current);
      li = logical.length - 1;
    }

    ciAtCol = new Array(cols);
    pendingWide = null;

    for (c = 0; c < cols; c++) {
      cell = line[c];
      if (!cell) cell = blankCell(defAttr);
      ch = cell[1];
      attr = cell[0];

      if (pendingWide !== null) {
        // Trailing half of a wide character: same logical character.
        ciAtCol[c] = pendingWide.index;
        pendingWide = null;
        continue;
      }

      obj = {
        ch: ch,
        attr: attr,
        wide: !!wide(ch),
        index: flat
      };

      if (obj.wide) pendingWide = obj;

      current.chars.push(obj);
      ciAtCol[c] = obj.index;
      flat++;
    }

    current.end = flat;

    phys[r] = {
      logical: li,
      ciAtCol: ciAtCol,
      startChar: firstChar(ciAtCol, logical[li].start),
      endChar: logical[li].end
    };
  }

  return {
    logical: logical,
    phys: phys,
    cols: cols,
    defAttr: defAttr,
    wide: wide,
    totalChars: flat
  };
}

function firstChar(ciAtCol, fallback) {
  for (var i = 0; i < ciAtCol.length; i++) {
    if (ciAtCol[i] != null) return ciAtCol[i];
  }
  return fallback;
}

/**
 * Project logical lines onto `cols` columns.
 */
function project(logical, cols, defAttr, wide) {
  if (cols < 2) cols = 2; // frozen views require at least two columns
  wide = wide || isWide;
  defAttr = defAttr == null ? 0 : defAttr;

  var rows = []
    , li
    , row
    , chars
    , i
    , char
    , cells
    , used
    , need;

  for (li = 0; li < logical.length; li++) {
    row = logical[li];
    chars = row.chars;
    cells = [];
    used = 0;

    for (i = 0; i < chars.length; i++) {
      char = chars[i];
      need = char.wide ? 2 : 1;

      // Wide characters never straddle the margin: move the whole
      // character to the next physical row when one column is left.
      if (used + need > cols) {
        rows.push(makeRow(cells, li, false, cols, defAttr, need === 2));
        cells = [];
        used = 0;
      }

      if (char.wide) {
        cells.push([char.attr, char.ch, char.index, 1]);
        cells.push([char.attr, ' ', char.index, 2]);
      } else {
        cells.push([char.attr, char.ch, char.index, 0]);
      }
      used += need;
    }

    rows.push(makeRow(cells, li, row.hard, cols, defAttr, false));
  }

  if (!rows.length) rows.push(makeRow([], 0, true, cols, defAttr, false));

  return rows;
}

function makeRow(cells, logical, hard, cols, defAttr, movedWide) {
  var out = []
    , i = 0
    , pad;

  for (; i < cells.length; i++) out.push(cells[i]);
  for (; out.length < cols; out.push([defAttr, ' ', null, 3])) {}
  out.logical = logical;
  out.hard = !!hard;
  out.movedWide = !!movedWide;
  return out;
}

/**
 * Selection state over a frozen snapshot.
 */
function SelectionView(lines, cols, viewRows, defAttr, wide, initialTop) {
  this.snapshot = createSnapshot(lines, cols, defAttr, wide);
  this.cols = Math.max(2, cols || 2);
  this.viewRows = Math.max(1, viewRows || 1);
  this.sel = null;
  this.anchorPos = null;
  this.anchorPadding = false;
  this.top = 0;
  this._rebuild();
  // Entering selection shows the screen as it was. When no explicit
  // physical top row is supplied, show the bottom of the snapshot.
  if (initialTop == null) {
    this.top = this._maxTop();
  } else {
    this.top = Math.min(initialTop, this._maxTop());
    if (this.top < 0) this.top = 0;
  }
}

SelectionView.prototype._rebuild = function() {
  this.proj = project(this.snapshot.logical, this.cols,
    this.snapshot.defAttr, this.snapshot.wide);
  this._mapRows();
  this._clampTop();
};

SelectionView.prototype._mapRows = function() {
  var total = this.snapshot.totalChars
    , charRow = new Array(total)
    , logicalFirst = []
    , r
    , row
    , c
    , cell
    , col
    , l
    , ci;

  for (r = 0; r < this.proj.length; r++) {
    row = this.proj[r];
    l = row.logical;
    if (logicalFirst[l] == null) logicalFirst[l] = r;
    col = 0;
    for (c = 0; c < row.length; c++) {
      cell = row[c];
      ci = cell[2];
      if (ci != null && cell[3] !== 2 && charRow[ci] == null) {
        charRow[ci] = r;
      }
    }
  }

  this.charRow = charRow;
  this.logicalFirst = logicalFirst;
};

SelectionView.prototype._maxTop = function() {
  // Near the end of the snapshot the viewport may be clamped upward so the
  // full window stays visible.
  return Math.max(0, this.proj.length - this.viewRows);
};

SelectionView.prototype._clampTop = function() {
  var max = this._maxTop();
  if (this.top > max) this.top = max;
  if (this.top < 0) this.top = 0;
};

SelectionView.prototype.setTop = function(top) {
  this.top = top;
  this._clampTop();
};

SelectionView.prototype.topAnchor = function() {
  var row
    , c
    , cell
    , l;

  if (!this.proj.length) return 0;
  if (this.top >= this.proj.length) this.top = this.proj.length - 1;
  row = this.proj[this.top];
  for (c = 0; c < row.length; c++) {
    cell = row[c];
    if (cell[2] != null && cell[3] !== 2) return cell[2];
  }
  l = this.snapshot.logical[row.logical];
  return l ? l.start : 0;
};

SelectionView.prototype.setSize = function(cols, viewRows) {
  var anchor = this.topAnchor();

  this.cols = Math.max(2, cols || 2);
  this.viewRows = Math.max(1, viewRows || 1);
  this._rebuild();

  var target = this._rowForBoundary(anchor);
  this.top = target == null ? 0 : target;
  this._clampTop();
};

SelectionView.prototype._rowForBoundary = function(ci) {
  if (ci == null) return null;
  if (ci < this.snapshot.totalChars && this.charRow[ci] != null) {
    return this.charRow[ci];
  }
  // Boundary at the very end: use the row holding the previous char.
  if (ci > 0 && this.charRow[ci - 1] != null) {
    return this.charRow[ci - 1];
  }
  return null;
};

/**
 * Return the cell under projection row `rowIndex` / column `x`.
 * Result: {ci, padding, pos, plus}.  `ci` is the character index (or the
 * boundary at the end of the logical line for padding), `plus` is 1 when
 * an inclusive endpoint adds the character.
 */
SelectionView.prototype.point = function(x, rowIndex) {
  var row
    , l
    , cell
    , ci;

  if (rowIndex < 0) rowIndex = 0;
  if (rowIndex >= this.proj.length) {
    l = this.snapshot.logical[this.snapshot.logical.length - 1];
    ci = l ? l.end : this.snapshot.totalChars;
    return {ci: ci, padding: true, pos: rowIndex * this.cols + x, plus: 0};
  }

  row = this.proj[rowIndex];
  l = this.snapshot.logical[row.logical];
  if (x < 0) x = 0;
  cell = row[x];
  if (!cell || cell[2] == null || cell[3] === 3) {
    ci = l ? l.end : this.snapshot.totalChars;
    return {ci: ci, padding: true, pos: rowIndex * this.cols + x, plus: 0};
  }
  return {ci: cell[2], padding: false, pos: rowIndex * this.cols + x, plus: 1};
};

SelectionView.prototype.setSelection = function(p1, p2) {
  var a
    , f
    , start
    , end;

  if (this.anchorPos == null) {
    // First selection: order the two endpoints geometrically.
    if (p2.pos < p1.pos) {
      a = p2;
      f = p1;
    } else {
      a = p1;
      f = p2;
    }
    this.anchorPos = a.ci;
    this.anchorPadding = a.padding;
  } else {
    // Extending: the stored anchor is fixed, the second argument is the
    // moving focus (matches term.js visual-mode semantics).
    a = {ci: this.anchorPos, padding: this.anchorPadding, pos: -1};
    f = p2;
  }

  if (a.ci <= f.ci) {
    start = a.ci;
    end = f.ci + f.plus;
  } else {
    start = f.ci;
    end = a.ci + (a.padding ? 0 : 1);
  }

  if (end < start) { var t = start; start = end; end = t; }
  this.sel = {start: start, end: end};
  return this.sel;
};

SelectionView.prototype.clearSelection = function() {
  this.sel = null;
  this.anchorPos = null;
  this.anchorPadding = false;
};

SelectionView.prototype.setSelectionFromCoords = function(x1, x2, y1, y2) {
  var p1 = this.point(x1, y1)
    , p2 = this.point(x2, y2);
  return this.setSelection(p1, p2);
};

SelectionView.prototype.copySelection = function() {
  if (!this.sel) return '';
  return this.copyRange(this.sel.start, this.sel.end);
};

/**
 * Copy logical character range [start, end).
 *
 * Soft wraps copy without a newline; every hard line boundary crossed
 * contributes exactly one newline.  Wide trailing cells are not text and
 * layout padding is never represented as a character.
 */
SelectionView.prototype.copyRange = function(start, end) {
  var logical = this.snapshot.logical
    , segments = []
    , l
    , i
    , char
    , row
    , text;

  for (l = 0; l < logical.length; l++) {
    row = logical[l];
    if (row.end <= start) continue;
    if (row.start >= end) break;
    text = '';
    for (i = 0; i < row.chars.length; i++) {
      char = row.chars[i];
      if (char.index < start || char.index >= end) continue;
      text += char.ch;
    }
    if (!text) continue;
    segments.push(text);
  }

  if (!segments.length) return '';

  // Trailing spaces are layout/blank padding, not copied text.
  for (i = 0; i < segments.length; i++) {
    segments[i] = segments[i].replace(/[ \t]+$/g, '');
  }

  // Logical rows are hard breaks; a soft wrap never split them, so one
  // newline per logical row boundary is exactly one per hard break.
  return segments.join('\n');
};

/**
 * Build a render buffer with selection highlighting.
 * The snapshot's own attributes are never modified.
 */
SelectionView.prototype.render = function(cursorX, cursorY) {
  var rows = []
    , r
    , row
    , cells
    , c
    , cell
    , ci
    , attr
    , hi
    , sel = this.sel;

  hi = this._highlightAttr;

  for (r = 0; r < this.proj.length; r++) {
    row = this.proj[r];
    cells = [];
    for (c = 0; c < this.cols; c++) {
      cell = row[c];
      if (!cell) cell = [this.snapshot.defAttr, ' ', null, 3];
      ci = cell[2];
      attr = cell[0];
      if (sel && ci != null && ci >= sel.start && ci < sel.end) {
        attr = (attr & ~0x1ff) | ((0x1ff << 9) | 4);
      }
      cells.push([attr, cell[1]]);
    }
    rows.push(cells);
  }

  return rows;
};

/**
 * Map a physical snapshot coordinate (physical row index within the snapshot,
 * column) to a logical character index.  Used when entering selection so the
 * view cursor starts where the live cursor was.
 */
SelectionView.prototype.charAtPhysical = function(row, col) {
  var phys = this.snapshot.phys[row];
  if (!phys) return this.snapshot.totalChars;
  var ciAt = phys.ciAtCol[col];
  return ciAt == null ? phys.endChar : ciAt;
};

SelectionView.prototype.pointAtChar = function(ci) {
  var coords = this.coordsOfChar(ci);
  if (coords) return coords;
  // Boundary/end: place at the first row of the logical line or the last
  // projection row.
  var line = this._lineContaining(ci);
  var first = this.logicalFirst[line];
  if (first == null) first = Math.max(0, this.proj.length - 1);
  return {row: first, x: 0};
};

SelectionView.prototype._lineContaining = function(ci) {
  var logical = this.snapshot.logical
    , i;
  for (i = 0; i < logical.length; i++) {
    if (ci >= logical[i].start && ci < logical[i].end) return i;
  }
  return Math.max(0, logical.length - 1);
};

SelectionView.prototype.setHighlightAttr = function(attr) {
  this._highlightAttr = attr;
};

/**
 * Column and projection row of a character index (its lead cell), or null.
 */
SelectionView.prototype.coordsOfChar = function(ci) {
  var r = this._rowForBoundary(ci)
    , row
    , c
    , cell;

  if (r == null) return null;
  row = this.proj[r];
  for (c = 0; c < row.length; c++) {
    cell = row[c];
    if (cell[2] === ci && cell[3] !== 2) return {row: r, x: c};
  }
  return {row: r, x: 0};
};

/**
 * Describe the view cursor and locate it again after a rewrap.
 */
SelectionView.prototype.cursorPoint = function(x, rowIndex) {
  var p = this.point(x, rowIndex)
    , coords = p.padding ? null : this.coordsOfChar(p.ci);
  return {
    ci: p.ci,
    padding: p.padding,
    logical: rowIndex < this.proj.length
      ? this.proj[rowIndex].logical
      : Math.max(this.snapshot.logical.length - 1, 0),
    x: x,
    coords: coords
  };
};

SelectionView.prototype.cursorCoords = function(point) {
  var coords;
  if (!point || point.padding) {
    var first = this.logicalFirst[point ? point.logical : 0];
    if (first == null) first = 0;
    var row = this.proj[first] || this.proj[0];
    return {row: first, x: Math.min(point ? point.x : 0, this.cols - 1)};
  }
  coords = this.coordsOfChar(point.ci);
  if (coords) return coords;
  return {row: this.top, x: 0};
};

return {
  isWide: isWide,
  createSnapshot: createSnapshot,
  project: project,
  SelectionView: SelectionView
};

});
