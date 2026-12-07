/**
 * Optional merged-cell editing for Quill's table module.
 *
 * Usage (browser, after the official vendor/quill.js bundle has set window.Quill):
 *
 *   import { register } from './app/merged-table.mjs';
 *   register(window.Quill);
 *   const editor = new Quill('#editor', { modules: { table: true } });
 *   const table = editor.getModule('table');
 *   table.getGrid(editor.root.querySelector('table'));
 *   table.mergeCells(tableEl, { top: 0, left: 0, bottom: 1, right: 2 });
 *   table.splitCell(tableEl, 0, 0);
 *
 * The persisted structure is the Delta: every paragraph ending inside a cell
 * carries the block format
 *
 *   attributes.table = { tableId, cellId, row, col, rowspan, colspan }
 *
 * Coordinates are 0-based and half-open rectangles are [top, bottom) x
 * [left, right). Each paragraph of one cell repeats the same descriptor.
 * The live Quill blot tree (resolved through Quill.find) is the only model
 * used for geometry; no shadow document is kept in sync.
 */

const ID_SEQ = { value: 0 };

function uid(prefix) {
  ID_SEQ.value += 1;
  const rand =
    (typeof crypto !== 'undefined' && crypto.getRandomValues
      ? Array.from(crypto.getRandomValues(new Uint32Array(2)), (n) =>
          n.toString(36),
        ).join('')
      : Math.random().toString(36).slice(2, 10)) || 'x';
  return `${prefix}-${Date.now().toString(36)}-${rand.slice(0, 10)}-${ID_SEQ.value}`;
}

function isPlainObject(value) {
  return value !== null && typeof value === 'object' && !Array.isArray(value);
}

function isInteger(value) {
  return typeof value === 'number' && Number.isInteger(value);
}

function readDescriptorFromNode(node) {
  if (!node || node.nodeType !== 1) return null;
  const tableId = node.getAttribute('data-table-id');
  const cellId = node.getAttribute('data-cell-id');
  if (!tableId || !cellId) return null;
  const row = Number(node.getAttribute('data-row'));
  const col = Number(node.getAttribute('data-col'));
  const rowspan = Number(node.getAttribute('data-rowspan') || '1');
  const colspan = Number(node.getAttribute('data-colspan') || '1');
  if (![row, col, rowspan, colspan].every(Number.isInteger)) return null;
  return {
    tableId: String(tableId),
    cellId: String(cellId),
    row,
    col,
    rowspan: Math.max(1, rowspan),
    colspan: Math.max(1, colspan),
  };
}

/**
 * Split a Delta into paragraph lines.
 *
 * Each returned line is { contentOps: Op[], attrs: Object, hasNewline: bool }.
 * `attrs` are the attributes of the op that terminated the line (the block
 * format attributes, e.g. { table: descriptor }). Content ops have the
 * block-only `table` attribute stripped so it is never replayed as inline.
 */
function splitDeltaLines(delta) {
  const ops = (delta && delta.ops) || [];
  const lines = [];
  let current = { contentOps: [], attrs: {}, hasNewline: false };

  const stripTable = (attrs) => {
    if (!attrs || attrs.table === undefined) return attrs || {};
    const copy = { ...attrs };
    delete copy.table;
    return copy;
  };

  for (const op of ops) {
    if (typeof op.insert === 'string') {
      const attrs = op.attributes || {};
      const parts = op.insert.split('\n');
      parts.forEach((segment, index) => {
        if (index > 0) {
          current.attrs = attrs;
          current.hasNewline = true;
          lines.push(current);
          current = { contentOps: [], attrs: {}, hasNewline: false };
        }
        if (segment.length > 0) {
          current.contentOps.push({
            insert: segment,
            ...(Object.keys(stripTable(attrs)).length ? { attributes: stripTable(attrs) } : {}),
          });
        }
      });
    } else if (op.insert != null) {
      current.contentOps.push(op);
    }
  }
  if (current.contentOps.length > 0 || current.hasNewline) {
    lines.push(current);
  }
  return lines;
}

/**
 * Parse table paragraphs out of a Delta into table/cell models.
 * Returns { tables: Model[], byTable: Map<tableId, Model> }.
 */
function parseTableModels(delta) {
  const lines = splitDeltaLines(delta);
  const byTable = new Map();
  const tableOrder = [];

  for (const line of lines) {
    const descriptor = line.attrs && line.attrs.table;
    if (!isPlainObject(descriptor)) continue;
    const { tableId, cellId } = descriptor;
    if (typeof tableId !== 'string' || !tableId || typeof cellId !== 'string' || !cellId) {
      continue;
    }
    let model = byTable.get(tableId);
    if (!model) {
      model = { tableId, cells: [], byCell: new Map(), rows: 0, cols: 0 };
      byTable.set(tableId, model);
      tableOrder.push(tableId);
    }
    let cell = model.byCell.get(cellId);
    if (!cell) {
      cell = { desc: { ...descriptor }, lines: [] };
      model.byCell.set(cellId, cell);
      model.cells.push(cell);
    } else {
      // Same cell repeats its descriptor on every paragraph; keep the
      // latest (coordinates/spans are identical in valid documents).
      cell.desc = { ...descriptor };
    }
    cell.lines.push(line);
  }

  for (const model of byTable.values()) {
    let rows = 0;
    let cols = 0;
    for (const cell of model.cells) {
      const d = cell.desc;
      rows = Math.max(rows, d.row + d.rowspan);
      cols = Math.max(cols, d.col + d.colspan);
    }
    model.rows = rows;
    model.cols = cols;
  }

  return { tables: tableOrder.map((id) => byTable.get(id)), byTable };
}

/**
 * Rewrite legacy `attributes.table = 'row-xxxx'` string format into the
 * object descriptor format. Old rows are numbered by first appearance of
 * the shared row string; every old cell becomes a 1x1 cell.
 */
function convertLegacyDelta(Delta, delta) {
  const lines = splitDeltaLines(delta);
  const rebuilt = new Delta();
  let run = null;
  let runNumber = 0;

  const appendLine = (line, attrs) => {
    for (const op of line.contentOps) {
      rebuilt.push(op);
    }
    if (line.hasNewline || attrs !== line.attrs) {
      rebuilt.insert('\n', attrs);
    }
  };

  for (const line of lines) {
    const rawTable = line.attrs && line.attrs.table;
    if (typeof rawTable === 'string') {
      if (!run) {
        runNumber += 1;
        run = { tableId: `legacy-table-${runNumber}-${ID_SEQ.value}`, rowByString: new Map(), colByRow: new Map() };
      }
      let row = run.rowByString.get(rawTable);
      if (row === undefined) {
        row = run.rowByString.size;
        run.rowByString.set(rawTable, row);
        run.colByRow.set(row, 0);
      }
      const col = run.colByRow.get(row);
      run.colByRow.set(row, col + 1);
      const descriptor = {
        tableId: run.tableId,
        cellId: `legacy-cell-r${row}-c${col}`,
        row,
        col,
        rowspan: 1,
        colspan: 1,
      };
      appendLine(line, { ...line.attrs, table: descriptor });
    } else {
      // A non-table paragraph separates legacy table runs.
      run = null;
      appendLine(line, line.attrs || {});
    }
  }
  return rebuilt;
}

function normalizeIncomingDelta(Delta, input) {
  if (input == null) return input;
  const delta = input instanceof Delta ? input : new Delta(input);
  const hasLegacyString = (delta.ops || []).some(
    (op) => op.attributes && typeof op.attributes.table === 'string',
  );
  if (!hasLegacyString) return delta;
  return convertLegacyDelta(Delta, delta);
}

function serializeCells(Delta, cells) {
  const delta = new Delta();
  const ordered = cells.slice().sort((a, b) => {
    const da = a.desc;
    const db = b.desc;
    return da.row - db.row || da.col - db.col || da.cellId.localeCompare(db.cellId);
  });
  for (const cell of ordered) {
    for (const line of cell.lines) {
      for (const op of line.contentOps) {
        delta.push(op);
      }
      delta.insert('\n', { ...line.attrs, table: cell.desc });
    }
  }
  return delta;
}

/**
 * Build the 2D owner matrix for a live TableContainer blot.
 * Every logical position must have exactly one owner.
 */
function readGrid(tableBlot, MergedTableCell) {
  const tdBlots = tableBlot.descendants(MergedTableCell);
  const anchors = [];
  for (const td of tdBlots) {
    const desc = readDescriptorFromNode(td.domNode);
    if (!desc) continue;
    anchors.push({ ...desc, td });
  }
  anchors.sort((a, b) => a.row - b.row || a.col - b.col || a.cellId.localeCompare(b.cellId));

  const rows = anchors.reduce((max, a) => Math.max(max, a.row + a.rowspan), 0);
  const cols = anchors.reduce((max, a) => Math.max(max, a.col + a.colspan), 0);
  const slots = Array.from({ length: rows }, () => Array(cols).fill(null));
  const owner = Array.from({ length: rows }, () => Array(cols).fill(null));
  let valid = true;

  for (const anchor of anchors) {
    for (let r = anchor.row; r < anchor.row + anchor.rowspan; r += 1) {
      for (let c = anchor.col; c < anchor.col + anchor.colspan; c += 1) {
        if (r < 0 || c < 0 || r >= rows || c >= cols) {
          valid = false;
          continue;
        }
        if (slots[r][c] !== null) {
          valid = false; // overlapping spans
        }
        slots[r][c] = anchor.cellId;
        owner[r][c] = anchor;
      }
    }
  }
  for (let r = 0; r < rows && valid; r += 1) {
    for (let c = 0; c < cols; c += 1) {
      if (slots[r][c] === null) {
        valid = false; // uncovered hole
      }
    }
  }

  return { rows, cols, slots, owner, anchors, valid };
}

function resolveTableBlot(Quill, quill, tableInput) {
  if (tableInput == null) return null;
  // Already a TableContainer-like blot.
  if (isPlainObject(tableInput) && typeof tableInput.statics === 'object') {
    let cur = tableInput;
    while (cur) {
      if (cur.statics && cur.statics.blotName === 'table-container') return cur;
      cur = cur.parent;
    }
  }
  if (tableInput instanceof HTMLElement || (tableInput && tableInput.nodeType === 1)) {
    let blot = Quill.find(tableInput, false);
    if (!blot) blot = Quill.find(tableInput, true);
    let cur = blot;
    while (cur) {
      if (cur.statics && cur.statics.blotName === 'table-container') return cur;
      cur = cur.parent;
    }
    // Quill.find may only know the TD; walk the DOM up as a fallback and
    // resolve the TABLE through Quill.find.
    let node = tableInput;
    while (node && node.nodeType === 1) {
      if (node.tagName === 'TABLE') {
        const tableBlot = Quill.find(node, false) || Quill.find(node, true);
        if (tableBlot && tableBlot.statics && tableBlot.statics.blotName === 'table-container') {
          return tableBlot;
        }
      }
      node = node.parentNode;
    }
  }
  // Last resort: a DOM selector string.
  if (typeof tableInput === 'string') {
    const el = quill.root.querySelector(tableInput);
    if (el) return resolveTableBlot(Quill, quill, el);
  }
  return null;
}

function findTableElementByTableId(quill, tableId) {
  const tds = quill.root.querySelectorAll('td[data-table-id]');
  for (const td of tds) {
    if (td.getAttribute('data-table-id') === tableId) {
      return td.closest('table');
    }
  }
  return null;
}

/**
 * Find the character range of the contiguous paragraph lines that belong to
 * `tableId` inside a content Delta. Coordinates are Delta character offsets
 * (the same coordinate system Delta.slice uses), so this stays consistent
 * even if the live blot offsets and a cached delta ever drift.
 */
function findTableDeltaRange(delta, tableId) {
  const ops = (delta && delta.ops) || [];
  let pos = 0;
  let lineStart = 0;
  let rangeStart = -1;
  let rangeEnd = -1;

  const noteLine = (lineEndExclusive, attrs) => {
    const descriptor = attrs && attrs.table;
    if (isPlainObject(descriptor) && descriptor.tableId === tableId) {
      if (rangeStart < 0) rangeStart = lineStart;
      rangeEnd = lineEndExclusive;
    }
  };

  for (const op of ops) {
    if (typeof op.insert === 'string') {
      const s = op.insert;
      const attrs = op.attributes || {};
      let idx = 0;
      while (idx < s.length) {
        const newline = s.indexOf('\n', idx);
        if (newline === -1) {
          pos += s.length - idx;
          break;
        }
        const lineEndExclusive = pos + (newline - idx) + 1;
        noteLine(lineEndExclusive, attrs);
        pos = lineEndExclusive;
        lineStart = pos;
        idx = newline + 1;
      }
    } else if (op.insert != null) {
      pos += 1; // inline embed occupies one position
    }
  }

  return rangeStart >= 0 && rangeEnd > rangeStart ? { start: rangeStart, end: rangeEnd } : null;
}

/**
 * Replay Delta inline content (bold, links, inline embeds, ...) into a
 * freshly created paragraph blot without flattening anything to strings.
 */
function fillParagraph(Block, paragraph, contentOps, formatAt) {
  let index = 0;
  for (const op of contentOps) {
    if (typeof op.insert === 'string') {
      const text = op.insert;
      if (text.length > 0) {
        paragraph.insertAt(index, text);
        if (op.attributes) {
          for (const [name, value] of Object.entries(op.attributes)) {
            if (name === 'table') continue;
            formatAt(paragraph, index, text.length, name, value);
          }
        }
        index += text.length;
      }
    } else if (op.insert && typeof op.insert === 'object') {
      const key = Object.keys(op.insert)[0];
      if (key == null) continue;
      const value = op.insert[key];
      paragraph.insertAt(index, key, value);
      if (op.attributes) {
        for (const [name, attrValue] of Object.entries(op.attributes)) {
          if (name === 'table') continue;
          formatAt(paragraph, index, 1, name, attrValue);
        }
      }
      index += 1; // embeds occupy one Delta position
    }
  }
}

function defaultFormatAt(blot, index, length, name, value) {
  blot.formatAt(index, length, name, value);
}

function buildCanonicalTableBlot(quill, classes, model) {
  const { Block, MergedTableContainer, MergedTableBody, MergedTableRow, MergedTableCell } = classes;
  const scroll = quill.scroll;

  const table = scroll.create(MergedTableContainer.blotName);
  const body = scroll.create(MergedTableBody.blotName);
  table.appendChild(body);

  const rows = [];
  for (let r = 0; r < model.rows; r += 1) {
    const row = scroll.create(MergedTableRow.blotName);
    body.appendChild(row);
    rows.push(row);
  }

  const cells = model.cells.slice().sort((a, b) => {
    return a.desc.row - b.desc.row || a.desc.col - b.desc.col;
  });

  for (const cell of cells) {
    const desc = cell.desc;
    const td = scroll.create(MergedTableCell.blotName, desc);
    for (const line of cell.lines) {
      const paragraph = scroll.create(Block.blotName);
      td.appendChild(paragraph);
      fillParagraph(Block, paragraph, line.contentOps, defaultFormatAt);
      // Preserve non-table block formats (alignment etc.) on the paragraph.
      if (line.attrs) {
        for (const [name, value] of Object.entries(line.attrs)) {
          if (name === 'table') continue;
          try {
            paragraph.format(name, value);
          } catch {
            // Unknown block format: the content is still preserved.
          }
        }
      }
    }
    if (cell.lines.length === 0) {
      td.appendChild(scroll.create(Block.blotName));
    }

    const rowBlot = rows[desc.row];
    if (!rowBlot) continue;
    // Insert in column order among the anchor TDs already in this row.
    let ref = null;
    rowBlot.children.forEach((child) => {
      if (ref) return;
      const childDesc = readDescriptorFromNode(child.domNode);
      if (childDesc && childDesc.col > desc.col) {
        ref = child;
      }
    });
    rowBlot.insertBefore(td, ref);
  }

  return table;
}

function canonicalStateMatches(tableBlot, classes, model) {
  const { Block, MergedTableRow, MergedTableCell } = classes;
  const rowBlots = tableBlot.descendants(MergedTableRow);
  if (rowBlots.length !== model.rows) return false;
  const tdBlots = tableBlot.descendants(MergedTableCell);
  if (tdBlots.length !== model.cells.length) return false;

  const byCell = new Map();
  for (const td of tdBlots) {
    const desc = readDescriptorFromNode(td.domNode);
    if (!desc || desc.tableId !== model.tableId) return false;
    if (byCell.has(desc.cellId)) return false; // paragraph TDs not regrouped yet
    byCell.set(desc.cellId, td);
  }
  for (const cell of model.cells) {
    const td = byCell.get(cell.desc.cellId);
    if (!td) return false;
    const desc = readDescriptorFromNode(td.domNode);
    const d = cell.desc;
    if (
      desc.row !== d.row ||
      desc.col !== d.col ||
      desc.rowspan !== d.rowspan ||
      desc.colspan !== d.colspan
    ) {
      return false;
    }
    const paragraphCount = td.descendants(Block).length;
    if (paragraphCount !== cell.lines.length) return false;
  }
  return true;
}

/**
 * Rebuild every table subtree so the live blot/DOM tree matches the Delta
 * descriptor model. Idempotent: already-canonical tables are left alone
 * (this is what keeps caret/typing undisturbed).
 *
 * `sourceDelta` is the Delta that was just applied (the authoritative
 * content); when omitted the live editor Delta is used. Passing the applied
 * Delta matters because Quill's generic renderer can route the first line of
 * a setContents through its special first-block path before the canonical
 * table tree exists.
 */
function repairTables(quill, Quill, classes, sourceDelta) {
  if (!quill || !quill.root) return;
  let delta = sourceDelta;
  if (!delta) {
    try {
      delta = quill.getContents();
    } catch {
      return;
    }
  }
  const { tables } = parseTableModels(delta);
  if (tables.length === 0) return;

  for (const model of tables) {
    try {
      let oldTable = null;
      const tableEl = findTableElementByTableId(quill, model.tableId);
      if (tableEl) {
        oldTable = Quill.find(tableEl, false) || Quill.find(tableEl, true);
        while (oldTable && oldTable.statics && oldTable.statics.blotName !== 'table-container') {
          oldTable = oldTable.parent;
        }
      }
      if (oldTable && canonicalStateMatches(oldTable, classes, model)) {
        continue;
      }
      const canonical = buildCanonicalTableBlot(quill, classes, model);
      if (oldTable && oldTable.parent) {
        oldTable.parent.insertBefore(canonical, oldTable);
        oldTable.remove();
      } else {
        quill.scroll.appendChild(canonical);
      }
    } catch (error) {
      if (typeof console !== 'undefined' && console.warn) {
        console.warn('merged-table: repair failed for table', model.tableId, error);
      }
    }
  }

  // Sweep renderer leftovers: tables that carry no recognized model id.
  const modelIds = new Set(tables.map((m) => m.tableId));
  const leftovers = Array.from(quill.root.querySelectorAll('table')).filter((el) => {
    const idTd = el.querySelector('td[data-table-id]');
    const id = idTd ? idTd.getAttribute('data-table-id') : null;
    return !id || !modelIds.has(id);
  });
  for (const el of leftovers) {
    const blot = Quill.find(el, false) || Quill.find(el, true);
    if (blot && typeof blot.remove === 'function') blot.remove();
    else if (el.parentNode) el.parentNode.removeChild(el);
  }

  try {
    quill.scroll.optimize();
  } catch {
    // Optimization is best-effort after an explicit canonical rebuild.
  }

  // The canonical tree serializes to `sourceDelta`; refresh Quill's cached
  // Editor delta so immediate getContents()/history math sees the rebuilt
  // structure. Editor.update() only recomputes the cache; it emits nothing.
  try {
    if (quill.editor && typeof quill.editor.update === 'function') {
      quill.editor.update();
    }
  } catch {
    // The next scroll update will recompute the delta anyway.
  }
}

function focusCell(quill, Quill, classes, tableId, cellId) {
  try {
    const tableEl = findTableElementByTableId(quill, tableId);
    if (!tableEl) return;
    const tableBlot = Quill.find(tableEl, false) || Quill.find(tableEl, true);
    const grid = readGrid(tableBlot, classes.MergedTableCell);
    const anchor = grid.anchors.find((a) => a.cellId === cellId);
    if (!anchor || !anchor.td) return;
    const paragraphs = anchor.td.descendants(classes.Block);
    const first = paragraphs[0] || anchor.td.children.head;
    if (!first) return;
    const index = first.offset(quill.scroll);
    quill.setSelection(index, 0, Quill.sources.SILENT);
  } catch {
    // Selection is a convenience after structural operations; history owns
    // undo/redo selection restoration.
  }
}

function register(Quill) {
  if (!Quill || typeof Quill !== 'function') {
    throw new Error('merged-table: register(Quill) requires the Quill constructor');
  }
  if (Quill.__mergedTableRegistered) {
    return Quill.__mergedTableModule;
  }

  const Delta = Quill.import('delta');
  const Block = Quill.import('blots/block');
  const Container = Quill.import('blots/container');
  const OriginalTableModule = Quill.import('modules/table');
  if (!Delta || !Block || !Container || !OriginalTableModule) {
    throw new Error('merged-table: required Quill core imports are unavailable');
  }

  /**
   * A cell is a TD container holding ordinary Paragraph (P) blots. Its
   * block format descriptor is exposed through formats() so every paragraph
   * inside the cell serializes the same { tableId, cellId, row, col, ... }.
   */
  class MergedTableCell extends Container {
    static blotName = 'table';
    static tagName = 'TD';
    static scope = Block.scope;
    static allowedChildren = [Block];

    static create(value) {
      const node = super.create();
      if (isPlainObject(value)) {
        node.setAttribute('data-table-id', String(value.tableId));
        node.setAttribute('data-cell-id', String(value.cellId));
        node.setAttribute('data-row', String(value.row));
        node.setAttribute('data-col', String(value.col));
        node.setAttribute('data-rowspan', String(value.rowspan || 1));
        node.setAttribute('data-colspan', String(value.colspan || 1));
        if ((value.rowspan || 1) > 1) node.setAttribute('rowspan', String(value.rowspan));
        if ((value.colspan || 1) > 1) node.setAttribute('colspan', String(value.colspan));
      } else if (value) {
        // Legacy string format (row id) during transitional rendering.
        node.setAttribute('data-row', String(value));
      }
      return node;
    }

    static formats(domNode) {
      const descriptor = readDescriptorFromNode(domNode);
      if (descriptor) return descriptor;
      const legacy = domNode.getAttribute('data-row');
      return legacy || undefined;
    }

    descriptor() {
      return readDescriptorFromNode(this.domNode);
    }

    formats() {
      const descriptor = this.descriptor();
      return descriptor ? { table: descriptor } : {};
    }

    applyDescriptor(value) {
      this.domNode.setAttribute('data-table-id', String(value.tableId));
      this.domNode.setAttribute('data-cell-id', String(value.cellId));
      this.domNode.setAttribute('data-row', String(value.row));
      this.domNode.setAttribute('data-col', String(value.col));
      this.domNode.setAttribute('data-rowspan', String(value.rowspan || 1));
      this.domNode.setAttribute('data-colspan', String(value.colspan || 1));
      if (value.rowspan > 1) this.domNode.setAttribute('rowspan', String(value.rowspan));
      else this.domNode.removeAttribute('rowspan');
      if (value.colspan > 1) this.domNode.setAttribute('colspan', String(value.colspan));
      else this.domNode.removeAttribute('colspan');
    }

    format(name, value) {
      if (name === 'table') {
        if (isPlainObject(value)) {
          this.applyDescriptor(value);
          return;
        }
        if (typeof value === 'string' && value) {
          this.domNode.setAttribute('data-row', value);
          return;
        }
        // Falsy table formatting (e.g. an attribute diff removal) must not
        // destroy the cell structure in this extension.
        return;
      }
      // Container blots have no BlockBlot-style format(); route generic
      // formats through the paragraph children via formatAt.
      if (typeof Container.prototype.format === 'function') {
        super.format(name, value);
      } else {
        this.formatAt(0, this.length(), name, value);
      }
    }

    formatAt(index, length, name, value) {
      // The table descriptor belongs to the cell itself, never to the
      // paragraph children (otherwise Quill would replace the P with a TD).
      if (name === 'table') {
        this.format(name, value);
        return;
      }
      super.formatAt(index, length, name, value);
    }

    insertAt(index, value, def) {
      // Delta rendering replays line text directly into the cell; route it
      // into a real Paragraph so the cell can hold multiple paragraphs.
      if (typeof value === 'string' && def == null && !value.includes('\n')) {
        let [child] = this.children.find(Math.max(0, index));
        if (!(child instanceof Block)) {
          const paragraph = this.scroll.create(Block.blotName);
          this.appendChild(paragraph);
          paragraph.insertAt(0, value);
          return;
        }
        child.insertAt(index, value);
        return;
      }
      super.insertAt(index, value, def);
    }
  }

  class MergedTableRow extends Container {
    static blotName = 'table-row';
    static tagName = 'TR';
    static allowedChildren = [MergedTableCell];

    /**
     * Empty rows are intentional: a row fully covered by a rowspan from the
     * row above still has to exist in the DOM and the logical grid. The
     * stock ParentBlot optimization removes empty containers, so skip that
     * branch while keeping required-container wrapping and child checks.
     */
    optimize(context) {
      if (
        this.statics.requiredContainer &&
        !(this.parent instanceof this.statics.requiredContainer)
      ) {
        this.wrap(this.statics.requiredContainer.blotName);
      }
      this.enforceAllowedChildren();
    }
  }

  class MergedTableBody extends Container {
    static blotName = 'table-body';
    static tagName = 'TBODY';
    static allowedChildren = [MergedTableRow];
  }

  class MergedTableContainer extends Container {
    static blotName = 'table-container';
    static tagName = 'TABLE';
    static allowedChildren = [MergedTableBody];
  }

  MergedTableCell.requiredContainer = MergedTableRow;
  MergedTableRow.requiredContainer = MergedTableBody;
  MergedTableBody.requiredContainer = MergedTableContainer;

  Quill.register(MergedTableCell, true);
  Quill.register(MergedTableRow, true);
  Quill.register(MergedTableBody, true);
  Quill.register(MergedTableContainer, true);

  const classes = {
    Delta,
    Block,
    Container,
    MergedTableCell,
    MergedTableRow,
    MergedTableBody,
    MergedTableContainer,
  };

  const repair = (quill, sourceDelta) => repairTables(quill, Quill, classes, sourceDelta);

  class MergedTableModule extends OriginalTableModule {
    // The inherited Table.register() would re-register the stock one-line
    // TableCell blots and clobber the enhanced ones above. Registration of
    // the enhanced blots happens explicitly in register(Quill).
    static register() {}

    /**
     * Return the logical grid of a live table.
     * @returns {{rows:number, cols:number, slots:string[][], anchors:object[], valid:boolean}}
     */
    getGrid(table) {
      const tableBlot = resolveTableBlot(Quill, this.quill, table);
      if (!tableBlot) {
        return { rows: 0, cols: 0, slots: [], anchors: [], valid: false, error: 'table-not-found' };
      }
      const grid = readGrid(tableBlot, MergedTableCell);
      // Strip blot references from the public anchors.
      return {
        rows: grid.rows,
        cols: grid.cols,
        slots: grid.slots.map((row) => row.slice()),
        anchors: grid.anchors.map(({ td, ...desc }) => ({ ...desc })),
        valid: grid.valid,
      };
    }

    _resolveGrid(table) {
      const tableBlot = resolveTableBlot(Quill, this.quill, table);
      if (!tableBlot) return { tableBlot: null, grid: null };
      return { tableBlot, grid: readGrid(tableBlot, MergedTableCell) };
    }

    /**
     * Merge the half-open rectangle [top,bottom) x [left,right).
     * Validates everything before touching Delta/DOM/selection/history.
     */
    mergeCells(table, rect) {
      try {
        const { tableBlot, grid } = this._resolveGrid(table);
        if (!tableBlot || !grid || !grid.valid) return false;
        const options = rect || {};
        const { top, left, bottom, right } = options;
        if (![top, left, bottom, right].every(isInteger)) return false;
        if (top < 0 || left < 0 || bottom > grid.rows || right > grid.cols) return false;
        if (top >= bottom || left >= right) return false;

        const inside = [];
        for (const anchor of grid.anchors) {
          const aBottom = anchor.row + anchor.rowspan;
          const aRight = anchor.col + anchor.colspan;
          const overlaps =
            anchor.row < bottom && top < aBottom && anchor.col < right && left < aRight;
          const contained =
            anchor.row >= top && anchor.col >= left && aBottom <= bottom && aRight <= right;
          // A span that crosses any rectangle edge cuts through a merged cell.
          if (overlaps && !contained) return false;
          if (contained) inside.push(anchor);
        }
        if (inside.length < 2) return false; // at least two complete cells

        const target =
          inside.find((a) => a.row === top && a.col === left) || grid.owner[top][left];
        if (!target) return false;

        const delta = this.quill.getContents();
        const models = parseTableModels(delta);
        const model = models.byTable.get(target.tableId);
        if (!model) return false;

        const newDescriptor = {
          tableId: target.tableId,
          cellId: target.cellId, // keep the top-left cell identity
          row: top,
          col: left,
          rowspan: bottom - top,
          colspan: right - left,
        };

        const insideIds = new Set(inside.map((a) => a.cellId));
        const mergedCell = {
          desc: newDescriptor,
          lines: inside
            .slice()
            .sort((a, b) => a.row - b.row || a.col - b.col)
            .flatMap((a) => {
              const cell = model.byCell.get(a.cellId);
              return cell ? cell.lines : [];
            }),
        };
        if (mergedCell.lines.length === 0) {
          mergedCell.lines = [
            { contentOps: [], attrs: { table: newDescriptor }, hasNewline: true },
          ];
        }

        const otherCells = model.cells
          .filter((c) => !insideIds.has(c.desc.cellId))
          .map((c) => ({ desc: c.desc, lines: c.lines }));

        const newTableDelta = serializeCells(Delta, [mergedCell, ...otherCells]);
        if (!this._commitTable(target.tableId, newTableDelta)) return false;
        focusCell(this.quill, Quill, classes, target.tableId, target.cellId);
        return true;
      } catch (error) {
        // Never leave a half-applied structural change: all validation is
        // upfront and Quill applies the Delta atomically.
        if (typeof console !== 'undefined' && console.warn) {
          console.warn('merged-table: mergeCells failed', error);
        }
        return false;
      }
    }

    /**
     * Split the merged cell owning logical position (row, col). The top-left
     * cell keeps its cellId and all content; every other covered position
     * becomes a fresh empty 1x1 cell with a new stable id.
     */
    splitCell(table, row, col) {
      try {
        if (!isInteger(row) || !isInteger(col)) return false;
        const { tableBlot, grid } = this._resolveGrid(table);
        if (!tableBlot || !grid || !grid.valid) return false;
        if (row < 0 || col < 0 || row >= grid.rows || col >= grid.cols) return false;

        const ownerId = grid.slots[row][col];
        const anchor = grid.owner[row][col];
        if (!ownerId || !anchor) return false;
        if (anchor.rowspan === 1 && anchor.colspan === 1) return false; // nothing merged

        const delta = this.quill.getContents();
        const models = parseTableModels(delta);
        const model = models.byTable.get(anchor.tableId);
        if (!model) return false;

        const r0 = anchor.row;
        const c0 = anchor.col;
        const keptDescriptor = {
          tableId: anchor.tableId,
          cellId: anchor.cellId,
          row: r0,
          col: c0,
          rowspan: 1,
          colspan: 1,
        };
        const keptModelCell = model.byCell.get(anchor.cellId);
        const keptCell = {
          desc: keptDescriptor,
          lines: keptModelCell
            ? keptModelCell.lines.map((line) => ({
                ...line,
                attrs: { ...line.attrs, table: keptDescriptor },
              }))
            : [{ contentOps: [], attrs: { table: keptDescriptor }, hasNewline: true }],
        };

        const newCells = [];
        for (let r = r0; r < r0 + anchor.rowspan; r += 1) {
          for (let c = c0; c < c0 + anchor.colspan; c += 1) {
            if (r === r0 && c === c0) continue;
            const descriptor = {
              tableId: anchor.tableId,
              cellId: uid('cell'),
              row: r,
              col: c,
              rowspan: 1,
              colspan: 1,
            };
            newCells.push({
              desc: descriptor,
              lines: [{ contentOps: [], attrs: { table: descriptor }, hasNewline: true }],
            });
          }
        }

        const otherCells = model.cells
          .filter((c) => c.desc.cellId !== anchor.cellId)
          .map((c) => ({ desc: c.desc, lines: c.lines }));

        const newTableDelta = serializeCells(Delta, [keptCell, ...newCells, ...otherCells]);
        if (!this._commitTable(anchor.tableId, newTableDelta)) return false;
        focusCell(this.quill, Quill, classes, anchor.tableId, anchor.cellId);
        return true;
      } catch (error) {
        if (typeof console !== 'undefined' && console.warn) {
          console.warn('merged-table: splitCell failed', error);
        }
        return false;
      }
    }

    /**
     * Span-aware balance: the stock balanceCells would append new TDs to
     * equalize row lengths, which would fabricate cells for slots covered
     * by a rowspan/colspan. Our canonical tree is already complete; only
     * run the idempotent canonical repair (which skips canonical tables).
     */
    balanceTables() {
      repair(this.quill);
    }

    balanceCells() {
      repair(this.quill);
    }

    _selectionTableContext() {
      const range = this.quill.getSelection();
      let index = range ? range.index : null;
      if (index == null && this.quill.selection && this.quill.selection.savedRange) {
        index = this.quill.selection.savedRange.index;
      }
      let tableEl = null;
      let row = 0;
      let col = 0;
      if (index != null) {
        const [line] = this.quill.getLine(index) || [];
        let cur = line;
        while (cur) {
          if (cur.statics && cur.statics.blotName === 'table') {
            tableEl = cur.domNode.closest('table');
            const desc = readDescriptorFromNode(cur.domNode);
            if (desc) {
              row = desc.row;
              col = desc.col;
            }
            break;
          }
          cur = cur.parent;
        }
      }
      if (!tableEl) {
        tableEl = this.quill.root.querySelector('table');
        if (tableEl) {
          const firstTd = tableEl.querySelector('td[data-table-id]');
          const desc = firstTd ? readDescriptorFromNode(firstTd) : null;
          if (desc) {
            row = desc.row;
            col = desc.col;
          }
        }
      }
      if (!tableEl) return null;
      const { tableBlot, grid } = this._resolveGrid(tableEl);
      if (!tableBlot || !grid || !grid.valid) return null;
      return { tableEl, tableBlot, grid, row, col };
    }

    _hasSpans(grid) {
      return grid.anchors.some((a) => a.rowspan > 1 || a.colspan > 1);
    }

    /**
     * Commit a rebuilt table Delta by replacing that table's line range in
     * the full document Delta and going through setContents (the same render
     * path used by JSON reopen). The patched prototype runs the canonical
     * repair afterwards; this is a single USER history step.
     */
    _commitTable(tableId, newTableDelta) {
      const current = this.quill.getContents();
      const range = findTableDeltaRange(current, tableId);
      if (!range) return false;
      const before = current.slice(0, range.start);
      const after = current.slice(range.end);
      const next = new Delta().concat(before).concat(newTableDelta).concat(after);
      this.quill.setContents(next, Quill.sources.USER);
      return true;
    }

    _replaceTableModel(context, cells) {
      const newTableDelta = serializeCells(Delta, cells);
      const tableId = context.grid.anchors[0] && context.grid.anchors[0].tableId;
      if (!tableId) return false;
      return this._commitTable(tableId, newTableDelta);
    }

    insertRow(offset) {
      const context = this._selectionTableContext();
      if (!context) return false;
      if (this._hasSpans(context.grid)) return false;
      const at = context.row + (typeof offset === 'number' ? offset : 1);
      const model = parseTableModels(this.quill.getContents()).byTable.get(
        context.grid.anchors[0].tableId,
      );
      if (!model) return false;
      const columnCount = context.grid.cols;
      const cells = [];
      for (const cell of model.cells) {
        const d = cell.desc;
        const shifted = d.row >= at ? { ...d, row: d.row + 1 } : { ...d };
        cells.push({ desc: shifted, lines: cell.lines });
      }
      const newRowCells = [];
      for (let c = 0; c < columnCount; c += 1) {
        const descriptor = {
          tableId: context.grid.anchors[0].tableId,
          cellId: uid('cell'),
          row: at,
          col: c,
          rowspan: 1,
          colspan: 1,
        };
        newRowCells.push({
          desc: descriptor,
          lines: [{ contentOps: [], attrs: { table: descriptor }, hasNewline: true }],
        });
      }
      cells.push(...newRowCells);
      if (!this._replaceTableModel(context, cells)) return false;
      const newTableEl = findTableElementByTableId(this.quill, context.grid.anchors[0].tableId);
      const newGrid = this.getGrid(newTableEl);
      const target = newGrid.anchors.find((a) => a.row === at && a.col === 0);
      if (target) focusCell(this.quill, Quill, classes, target.tableId, target.cellId);
      return true;
    }

    insertRowAbove() {
      return this.insertRow(0);
    }

    insertRowBelow() {
      return this.insertRow(1);
    }

    deleteRow() {
      const context = this._selectionTableContext();
      if (!context) return false;
      if (this._hasSpans(context.grid)) return false;
      if (context.grid.rows <= 1) return false;
      const row = context.row;
      const tableId = context.grid.anchors[0].tableId;
      const model = parseTableModels(this.quill.getContents()).byTable.get(tableId);
      if (!model) return false;
      const cells = [];
      for (const cell of model.cells) {
        const d = cell.desc;
        if (d.row === row) continue; // remove the whole row's anchor cells
        const shifted = d.row > row ? { ...d, row: d.row - 1 } : { ...d };
        cells.push({ desc: shifted, lines: cell.lines });
      }
      if (!this._replaceTableModel(context, cells)) return false;
      return true;
    }

    insertColumn(offset) {
      const context = this._selectionTableContext();
      if (!context) return false;
      if (this._hasSpans(context.grid)) return false;
      const at = context.col + (typeof offset === 'number' ? offset : 1);
      const tableId = context.grid.anchors[0].tableId;
      const model = parseTableModels(this.quill.getContents()).byTable.get(tableId);
      if (!model) return false;
      const rowCount = context.grid.rows;
      const cells = [];
      for (const cell of model.cells) {
        const d = cell.desc;
        const shifted = d.col >= at ? { ...d, col: d.col + 1 } : { ...d };
        cells.push({ desc: shifted, lines: cell.lines });
      }
      for (let r = 0; r < rowCount; r += 1) {
        const descriptor = {
          tableId,
          cellId: uid('cell'),
          row: r,
          col: at,
          rowspan: 1,
          colspan: 1,
        };
        cells.push({
          desc: descriptor,
          lines: [{ contentOps: [], attrs: { table: descriptor }, hasNewline: true }],
        });
      }
      if (!this._replaceTableModel(context, cells)) return false;
      const newTableEl = findTableElementByTableId(this.quill, tableId);
      const newGrid = this.getGrid(newTableEl);
      const target = newGrid.anchors.find((a) => a.row === 0 && a.col === at);
      if (target) focusCell(this.quill, Quill, classes, target.tableId, target.cellId);
      return true;
    }

    insertColumnLeft() {
      return this.insertColumn(0);
    }

    insertColumnRight() {
      return this.insertColumn(1);
    }

    deleteColumn() {
      const context = this._selectionTableContext();
      if (!context) return false;
      if (this._hasSpans(context.grid)) return false;
      if (context.grid.cols <= 1) return false;
      const col = context.col;
      const tableId = context.grid.anchors[0].tableId;
      const model = parseTableModels(this.quill.getContents()).byTable.get(tableId);
      if (!model) return false;
      const cells = [];
      for (const cell of model.cells) {
        const d = cell.desc;
        if (d.col === col) continue;
        const shifted = d.col > col ? { ...d, col: d.col - 1 } : { ...d };
        cells.push({ desc: shifted, lines: cell.lines });
      }
      if (!this._replaceTableModel(context, cells)) return false;
      return true;
    }
  }

  Quill.register('modules/table', MergedTableModule, true);

  // Transparently read legacy string table formats and canonicalize the
  // enhanced tree after Delta-driven edits (setContents / history undo /
  // redo / updateContents).
  const originalSetContents = Quill.prototype.setContents;
  const originalUpdateContents = Quill.prototype.updateContents;

  Quill.prototype.setContents = function patchedSetContents(delta, source) {
    const normalized = normalizeIncomingDelta(Delta, delta);
    const result = originalSetContents.call(this, normalized, source);
    repair(this, normalized);
    return result;
  };

  Quill.prototype.updateContents = function patchedUpdateContents(delta, source) {
    const normalized = normalizeIncomingDelta(Delta, delta);
    const result = originalUpdateContents.call(this, normalized, source);
    repair(this, normalized);
    return result;
  };

  Quill.__mergedTableRegistered = true;
  Quill.__mergedTableModule = MergedTableModule;
  return MergedTableModule;
}

export { register };
export default { register };
