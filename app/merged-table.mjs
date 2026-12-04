/**
 * app/merged-table.mjs
 *
 * Optional merged-cell editing extension for the bundled Quill table module.
 *
 * Usage (browser, after vendor/quill.js sets window.Quill):
 *   const { register } = await import('../app/merged-table.mjs');
 *   register(window.Quill);
 *   const editor = new Quill('#editor', { modules: { table: true } });
 *   const table = editor.getModule('table');
 *   table.getGrid(editor.root.querySelector('table'));
 *   table.mergeCells(tableEl, { top: 0, left: 0, bottom: 2, right: 2 });
 *   table.splitCell(tableEl, 0, 0);
 *
 * The extension is opt-in: without calling register(), the shipped table
 * module and its legacy `table: 'row-xxxx'` string format behave exactly as
 * before.
 *
 * Persisted cell structure (Delta attributes on every paragraph newline of a
 * cell):
 *   { tableId, cellId, row, col, rowspan, colspan }
 * coordinates are 0-based; all paragraphs of one cell repeat the same
 * descriptor. The live DOM is a real <table> with one <td> per anchor cell,
 * the anchor <td> containing one or more normal <p> paragraphs, and
 * rowspan/colspan attributes carrying the span. Covered rows stay in the DOM
 * and in the logical grid.
 */

const EXT_FLAG = '__mergedTableExtensionInstalled';

function childrenArray(blot) {
  const out = [];
  if (blot && blot.children && typeof blot.children.forEach === 'function') {
    blot.children.forEach((child) => out.push(child));
  }
  return out;
}

function newId(prefix) {
  return `${prefix}-${Date.now().toString(36)}-${Math.random().toString(36).slice(2, 10)}`;
}

function isNonNegInt(value) {
  return typeof value === 'number' && Number.isInteger(value) && value >= 0;
}

function normalizeDescriptor(value) {
  if (value == null || typeof value !== 'object') return null;
  const tableId = value.tableId;
  const cellId = value.cellId;
  if (typeof tableId !== 'string' || tableId.length === 0) return null;
  if (typeof cellId !== 'string' || cellId.length === 0) return null;
  const row = Number(value.row);
  const col = Number(value.col);
  const rowspan = Number(value.rowspan ?? 1);
  const colspan = Number(value.colspan ?? 1);
  if (![row, col, rowspan, colspan].every(Number.isInteger)) return null;
  if (row < 0 || col < 0 || rowspan < 1 || colspan < 1) return null;
  return { tableId, cellId, row, col, rowspan, colspan };
}

function descriptorFromElement(el) {
  if (!el || el.nodeType !== 1) return null;
  const tableId = el.getAttribute('data-table-id');
  const cellId = el.getAttribute('data-cell-id');
  if (tableId == null || cellId == null) return null;
  const row = Number(el.getAttribute('data-row'));
  const col = Number(el.getAttribute('data-col'));
  const rowspan = Number(el.getAttribute('data-rowspan') || '1');
  const colspan = Number(el.getAttribute('data-colspan') || '1');
  if (![row, col, rowspan, colspan].every(Number.isInteger)) return null;
  if (row < 0 || col < 0 || rowspan < 1 || colspan < 1) return null;
  return { tableId, cellId, row, col, rowspan, colspan };
}

function writeDescriptor(el, desc) {
  el.setAttribute('data-table-id', desc.tableId);
  el.setAttribute('data-cell-id', desc.cellId);
  el.setAttribute('data-row', String(desc.row));
  el.setAttribute('data-col', String(desc.col));
  el.setAttribute('data-rowspan', String(desc.rowspan));
  el.setAttribute('data-colspan', String(desc.colspan));
  if (desc.rowspan > 1) el.setAttribute('rowspan', String(desc.rowspan));
  else el.removeAttribute('rowspan');
  if (desc.colspan > 1) el.setAttribute('colspan', String(desc.colspan));
  else el.removeAttribute('colspan');
}

/**
 * Rewrite legacy Delta ops that use the old `table: 'row-xxxx'` string
 * format into the object descriptor format.
 *
 * Old encoding: every cell paragraph's terminating newline carries the same
 * row id for all cells of one row; rows appear in document order. We number
 * the row groups by occurrence and turn every old cell into a 1x1 cell with
 * a fresh stable cellId.
 */
function normalizeLegacyDelta(Quill, input) {
  const DeltaCtor = Quill.import('delta');
  const rawOps = Array.isArray(input)
    ? input
    : input && Array.isArray(input.ops)
      ? input.ops
      : [];

  // Expand string inserts into atomic text / newline segments so attributes
  // on a combined "text\n" op land on the right line boundary.
  const segments = [];
  rawOps.forEach((op) => {
    if (op == null) return;
    if (typeof op.insert === 'string') {
      const attrs = op.attributes ? { ...op.attributes } : {};
      const parts = op.insert.split('\n');
      parts.forEach((part, index) => {
        if (part.length > 0) {
          segments.push({ type: 'text', text: part, attrs: { ...attrs } });
        }
        if (index < parts.length - 1) {
          segments.push({ type: 'newline', attrs: { ...attrs } });
        }
      });
    } else if (op.insert != null) {
      segments.push({ type: 'embed', op });
    } else {
      // retain / delete ops are preserved as-is
      segments.push({ type: 'op', op });
    }
  });

  // Walk newline segments that still carry a legacy string table value and
  // assign table/row/cell identities.
  let run = null; // { tableId, prevRowKey, rowIndex, colIndex }
  const legacyIdOf = (attrs) => {
    const t = attrs && attrs.table;
    return typeof t === 'string' && t.length > 0 ? t : null;
  };

  for (const seg of segments) {
    if (seg.type !== 'newline') continue;
    const legacyRowId = legacyIdOf(seg.attrs);
    if (legacyRowId == null) {
      run = null; // a normal paragraph breaks the table run
      continue;
    }
    if (run == null) {
      run = { tableId: newId('tbl'), prevRowKey: legacyRowId, rowIndex: 0, colIndex: 0 };
    } else if (run.prevRowKey !== legacyRowId) {
      run.prevRowKey = legacyRowId;
      run.rowIndex += 1;
      run.colIndex = 0;
    }
    const cellId = `${run.tableId}-r${run.rowIndex}c${run.colIndex}`;
    seg.attrs.table = {
      tableId: run.tableId,
      cellId,
      row: run.rowIndex,
      col: run.colIndex,
      rowspan: 1,
      colspan: 1,
    };
    run.colIndex += 1;
  }

  const outOps = [];
  for (const seg of segments) {
    if (seg.type === 'text') {
      // The line's table descriptor is carried by the terminating newline;
      // never leave a (legacy) table attribute on a text run.
      const attrs = { ...seg.attrs };
      delete attrs.table;
      const finalAttrs = Object.keys(attrs).length ? attrs : undefined;
      outOps.push(finalAttrs ? { insert: seg.text, attributes: finalAttrs } : { insert: seg.text });
    } else if (seg.type === 'newline') {
      const attrs = Object.keys(seg.attrs).length ? seg.attrs : undefined;
      outOps.push(attrs ? { insert: '\n', attributes: attrs } : { insert: '\n' });
    } else {
      outOps.push(seg.op);
    }
  }

  return DeltaCtor ? new DeltaCtor(outOps) : { ops: outOps };
}

export function register(Quill) {
  if (Quill[EXT_FLAG]) {
    return Quill[EXT_FLAG];
  }

  const Parchment = Quill.import('parchment');
  const OriginalTableModule = Quill.import('modules/table');
  const ParagraphBlot = Quill.import('blots/block') || Parchment.BlockBlot;
  const QuillContainer = Quill.import('blots/container') || Parchment.ContainerBlot;
  // Capture the stock row/body blots before overriding the registry, so the
  // enhanced row remains an accepted child of the stock table-body blot.
  const StockTableRow = Quill.import('formats/table-row');
  const TableBodyBlot = Quill.import('formats/table-body');

  // ------------------------------------------------------------------
  // Blots: a TD is a container of normal paragraph (<p>) blots instead of
  // being a single block itself. Extending Quill's Container keeps the
  // blots accepted by Scroll.allowedChildren during wrapping/optimize.
  // ------------------------------------------------------------------
  class MergedTableCell extends QuillContainer {
    static blotName = 'table';
    static tagName = 'TD';
    static allowedChildren = [ParagraphBlot];
    static defaultChild = ParagraphBlot;

    checkMerge() {
      // Neighbouring anchor cells (different cellIds/spans) must never be
      // auto-merged by ContainerBlot's sibling merge.
      return false;
    }

    static create(value) {
      const node = document.createElement('td');
      const desc = normalizeDescriptor(value);
      if (desc) {
        writeDescriptor(node, desc);
      } else if (typeof value === 'string' && value.length > 0) {
        // Defensive path for legacy string values reaching blot creation.
        node.setAttribute('data-row', value);
      }
      return node;
    }

    descriptor() {
      return descriptorFromElement(this.domNode);
    }

    formats() {
      const desc = this.descriptor();
      return desc ? { table: desc } : {};
    }

    /**
     * Text inserted straight into the cell (e.g. inline content routed by
     * Quill's block insertion helpers) belongs to a paragraph. Route by the
     * cumulative index so multi-op inline deltas keep their positions.
     */
    insertAt(index, value, def) {
      const safeIndex = Math.max(0, Math.min(index, this.length()));
      const [child, offset] = this.children.find(safeIndex);
      if (child instanceof ParagraphBlot) {
        child.insertAt(offset, value, def);
        return;
      }
      const paragraph = this.scroll.create(ParagraphBlot.blotName);
      this.appendChild(paragraph);
      paragraph.insertAt(0, value, def);
    }

    /**
     * When a paragraph block is replaced by this cell blot (the standard
     * Quill line->format conversion), its inline children are moved into the
     * new TD directly. Wrap that loose inline content in a paragraph so the
     * cell always contains real paragraphs.
     */
    insertBefore(childBlot, refBlot) {
      if (childBlot instanceof ParagraphBlot) {
        super.insertBefore(childBlot, refBlot);
        return;
      }
      let paragraph = this.children.tail;
      if (!(paragraph instanceof ParagraphBlot)) {
        paragraph = this.scroll.create(ParagraphBlot.blotName);
        super.insertBefore(paragraph, null);
      }
      paragraph.insertBefore(childBlot, null);
    }
  }

  class MergedTableRow extends (StockTableRow || QuillContainer) {
    static blotName = 'table-row';
    static tagName = 'TR';
    static allowedChildren = [MergedTableCell];

    checkMerge() {
      // Rows are authoritative grid rows; never let ContainerBlot merge
      // adjacent <tr> blots behind our back.
      return false;
    }

    optimize(context) {
      // ShadowBlot's required-container wrapping (TR must live in TBODY).
      if (
        this.statics.requiredContainer &&
        !(this.parent instanceof this.statics.requiredContainer)
      ) {
        this.wrap(this.statics.requiredContainer.blotName);
        return;
      }
      this.enforceAllowedChildren();
      // Deliberately do not remove an empty row: rows fully covered by a
      // span from above (or emptied by a merge) must remain in the DOM and
      // in the grid.
    }
  }

  MergedTableCell.requiredContainer = MergedTableRow;
  if (TableBodyBlot) {
    MergedTableRow.requiredContainer = TableBodyBlot;
  }

  // Register overrides into the shared Parchment registry and Quill imports.
  Quill.register({ 'formats/table': MergedTableCell }, true);
  Quill.register({ 'formats/table-row': MergedTableRow }, true);

  // ------------------------------------------------------------------
  // Module: extends the shipped table module.
  // ------------------------------------------------------------------
  class MergedTableModule extends OriginalTableModule {
    // The base Table.register() re-registers the stock one-paragraph TD
    // blots; our blots are registered explicitly by register(). No-op here
    // so registering this module class does not undo those overrides.
    static register() {}

    constructor(quill, options) {
      super(quill, options);
      this._mtReconciling = false;
      this.patchKeyboardBindings();
      // Any table-affecting change (typing, undo/redo applied as Delta) is
      // reconciled back into the canonical one-TD-per-cell model. The
      // reconciliation is a no-op once the tree is canonical.
      this.quill.on(Quill.events.TEXT_CHANGE, () => {
        try {
          this.reconcileAll();
        } catch (err) {
          // Never let reconciliation break the editor event pipeline.
          // eslint-disable-next-line no-console
          console.error('[merged-table] reconcile failed', err);
        }
      });
    }

    // ---- table resolution -------------------------------------------------

    resolveTable(table) {
      if (table == null) {
        const [resolved] = this.getTable();
        return resolved || null;
      }
      if (typeof table === 'string') {
        const el = this.quill.root.querySelector(table);
        table = el || null;
      }
      if (table instanceof Node) {
        const blot = Quill.find(table, true) || this.quill.scroll.find(table, true);
        if (!blot) return null;
        table = blot;
      }
      if (!table || typeof table !== 'object' || !table.statics) return null;
      let current = table;
      // Accept a TABLE blot directly, or any cell/row/body blot inside it.
      while (current && current.statics && current.statics.blotName !== 'table-container') {
        current = current.parent;
      }
      if (!current || current.statics.blotName !== 'table-container') return null;
      return current;
    }

    getTable(range = this.quill.getSelection()) {
      if (!range) return [null, null, null, -1];
      const [line] = this.quill.getLine(range.index);
      const cell = this.findCellBlot(line);
      if (!cell) return [null, null, null, -1];
      const row = cell.parent;
      const body = row && row.parent;
      const table = body && body.parent;
      const lineOffset = line && typeof line.offset === 'function'
        ? range.index - line.offset(this.quill.scroll)
        : 0;
      return [table || null, row || null, cell, lineOffset];
    }

    findCellBlot(blot) {
      let current = blot;
      while (current) {
        if (current.statics && current.statics.blotName === 'table') return current;
        current = current.parent;
      }
      return null;
    }

    /**
     * Resolve the current selection for structural operations. Prefer the
     * live native-backed range; fall back to Quill's last good range when the
     * native selection is temporarily unavailable (e.g. right after a
     * programmatic structural edit in a headless DOM).
     */
    currentRange() {
      const live = this.quill.getSelection();
      if (live) return live;
      const selection = this.quill.selection;
      if (selection) {
        return selection.lastRange || selection.savedRange || null;
      }
      return null;
    }

    // ---- grid model -------------------------------------------------------

    /**
     * Build the logical grid of a live table blot.
     * Returns { rows, cols, slots, anchors, valid }.
     * slots[r][c] is the cellId that owns logical position (r,c).
     */
    getGrid(table) {
      const resolved = this.resolveTable(table);
      const empty = { rows: 0, cols: 0, slots: [], anchors: [], valid: false };
      if (!resolved) return empty;

      const cellBlots = resolved.descendants((blot) => {
        return !!blot && blot.statics && blot.statics.blotName === 'table';
      });

      const anchors = [];
      const seenCellIds = new Set();
      for (const td of cellBlots) {
        let desc = td.descriptor ? td.descriptor() : descriptorFromElement(td.domNode);
        if (!desc) {
          // Legacy string-only cell (defensive): assign a stable synthetic
          // identity from its DOM position.
          const rowIndex = this.rowIndexOf(td);
          const colIndex = this.cellColumnIndex(td, rowIndex);
          const tableEl = resolved.domNode;
          const tableId = tableEl.getAttribute('data-table-id') || `tbl-legacy-${tableEl.dataset?.mtSeq || 'x'}`;
          desc = {
            tableId,
            cellId: td._mtLegacyCellId || (td._mtLegacyCellId = `${tableId}-r${rowIndex}c${colIndex}`),
            row: rowIndex,
            col: colIndex,
            rowspan: 1,
            colspan: 1,
          };
        }
        if (!seenCellIds.has(desc.cellId)) {
          seenCellIds.add(desc.cellId);
          anchors.push({ ...desc, td });
        } else {
          // Duplicate TD for the same cellId (raw pre-reconcile state):
          // keep the first anchor; the paragraph-carrying duplicates are
          // handled by reconciliation.
          const existing = anchors.find((a) => a.cellId === desc.cellId);
          if (existing && !existing.duplicateTds) existing.duplicateTds = [];
          if (existing) existing.duplicateTds.push(td);
        }
      }

      let rows = 0;
      let cols = 0;
      for (const a of anchors) {
        rows = Math.max(rows, a.row + a.rowspan);
        cols = Math.max(cols, a.col + a.colspan);
      }

      const slots = Array.from({ length: rows }, () => new Array(cols).fill(null));
      let conflict = false;
      for (const a of anchors) {
        for (let dr = 0; dr < a.rowspan; dr += 1) {
          for (let dc = 0; dc < a.colspan; dc += 1) {
            const r = a.row + dr;
            const c = a.col + dc;
            if (r < 0 || c < 0 || r >= rows || c >= cols) {
              conflict = true;
              continue;
            }
            if (slots[r][c] != null && slots[r][c] !== a.cellId) conflict = true;
            slots[r][c] = a.cellId;
          }
        }
      }
      const fullyOwned = slots.every((row) => row.every((value) => typeof value === 'string' && value.length > 0));
      return { rows, cols, slots, anchors, valid: !conflict && fullyOwned && rows > 0 && cols > 0 };
    }

    rowIndexOf(td) {
      const tr = td.parent;
      if (!tr || !tr.parent) return 0;
      return tr.parent.children.indexOf(tr);
    }

    cellColumnIndex(td) {
      const tr = td.parent;
      if (!tr || !tr.children) return 0;
      let index = 0;
      let cur = tr.children.head;
      while (cur && cur !== td) {
        const d = cur.descriptor ? cur.descriptor() : descriptorFromElement(cur.domNode);
        index += d ? d.colspan : 1;
        cur = cur.next;
      }
      return index;
    }

    isCanonicalTable(table, grid) {
      if (!grid.valid) return false;
      const body = table.children && table.children.head;
      if (!body || !body.children) return false;
      const trs = body.children.map((row) => row);
      if (trs.length !== grid.rows) return false;

      const anchorByCell = new Map(grid.anchors.map((a) => [a.cellId, a]));
      for (const a of grid.anchors) {
        const tr = trs[a.row];
        if (!tr || tr === a.td.parent) {
          // a.td.parent should be the row at index a.row
        }
        if (!a.td.parent || tr !== a.td.parent) return false;
        if (a.td.domNode.getAttribute('data-cell-id') !== a.cellId) return false;
        if (a.td.domNode.getAttribute('rowspan') !== (a.rowspan > 1 ? String(a.rowspan) : null) &&
            a.rowspan > 1) return false;
        if (a.rowspan === 1 && a.td.domNode.hasAttribute('rowspan')) return false;
        if (a.colspan === 1 && a.td.domNode.hasAttribute('colspan')) return false;
        if (a.colspan > 1 && a.td.domNode.getAttribute('colspan') !== String(a.colspan)) return false;
        // Every anchor TD contains at least one real paragraph.
        const paragraphCount = childrenArray(a.td)
          .filter((child) => child instanceof ParagraphBlot).length;
        if (paragraphCount < 1) return false;
        // No loose inline children directly under the TD.
        for (const direct of childrenArray(a.td)) {
          if (!(direct instanceof ParagraphBlot)) return false;
        }
      }

      // TDs inside each row must be ordered by anchor column.
      for (let r = 0; r < trs.length; r += 1) {
        let lastCol = -1;
        let cur = trs[r].children.head;
        while (cur) {
          const d = cur.descriptor ? cur.descriptor() : descriptorFromElement(cur.domNode);
          if (!d || d.row !== r) return false;
          if (d.col < lastCol) return false;
          lastCol = d.col;
          cur = cur.next;
        }
      }
      void anchorByCell;
      return true;
    }

    // ---- reconciliation: raw per-line TDs -> canonical grid ---------------

    reconcileAll() {
      if (this._mtReconciling) return;
      this._mtReconciling = true;
      try {
        const tables = this.quill.scroll.descendants((blot) => {
          return !!blot && blot.statics && blot.statics.blotName === 'table-container';
        });
        tables.forEach((table) => {
          try {
            this.reconcileTable(table);
          } catch (err) {
            // eslint-disable-next-line no-console
            console.error('[merged-table] reconcileTable failed', err);
          }
        });
        // The bulk ingestion path can split one logical table (notably when
        // the first rendered block is an empty cell) into several TABLE
        // fragments sharing a tableId. Reunite them into one canonical table.
        try {
          this.reuniteTableFragments(tables);
        } catch (err) {
            // eslint-disable-next-line no-console
            console.error('[merged-table] reunite failed', err);
        }
        this.invalidateBlockCaches();
      } finally {
        this._mtReconciling = false;
      }
    }

    /**
     * Merge TABLE fragments that carry the same descriptor tableId into a
     * single canonical grid, moving the live paragraph blots (and therefore
     * inline formats/embeds) rather than re-serializing content.
     */
    reuniteTableFragments(tables) {
      const list = tables && tables.length ? tables : this.quill.scroll.descendants((blot) => {
        return !!blot && blot.statics && blot.statics.blotName === 'table-container';
      });
      if (list.length < 2) return;

      const tablesById = new Map();
      list.forEach((table) => {
        const tds = table.descendants((blot) => {
          return !!blot && blot.statics && blot.statics.blotName === 'table';
        });
        tds.forEach((td) => {
          const desc = td.descriptor ? td.descriptor() : descriptorFromElement(td.domNode);
          if (!desc) return;
          if (!tablesById.has(desc.tableId)) tablesById.set(desc.tableId, new Set());
          tablesById.get(desc.tableId).add(table);
        });
      });

      tablesById.forEach((fragmentSet, tableId) => {
        if (fragmentSet.size < 2) return;
        const fragments = list.filter((table) => fragmentSet.has(table));
        this.mergeTableFragments(tableId, fragments);
      });
    }

    mergeTableFragments(tableId, fragments) {
      const groups = new Map();
      fragments.forEach((table) => {
        const tds = table.descendants((blot) => {
          return !!blot && blot.statics && blot.statics.blotName === 'table';
        });
        tds.forEach((td) => {
          const desc = td.descriptor ? td.descriptor() : descriptorFromElement(td.domNode);
          if (!desc) return;
          let group = groups.get(desc.cellId);
          if (!group) {
            group = { desc, paragraphs: [] };
            groups.set(desc.cellId, group);
          }
          childrenArray(td)
            .filter((child) => child instanceof ParagraphBlot)
            .forEach((p) => group.paragraphs.push(p));
        });
      });
      if (groups.size === 0) return;

      const groupList = [...groups.values()].sort((a, b) => {
        return a.desc.row - b.desc.row || a.desc.col - b.desc.col;
      });
      let rows = 0;
      let cols = 0;
      groupList.forEach((g) => {
        rows = Math.max(rows, g.desc.row + g.desc.rowspan);
        cols = Math.max(cols, g.desc.col + g.desc.colspan);
      });

      const newTable = this.quill.scroll.create('table-container');
      const newBody = this.quill.scroll.create('table-body');
      newTable.appendChild(newBody);
      newTable.domNode.setAttribute('data-table-id', tableId);
      const newRows = [];
      for (let r = 0; r < rows; r += 1) {
        const tr = this.quill.scroll.create(MergedTableRow.blotName);
        newRows.push(tr);
        newBody.appendChild(tr);
      }
      groupList.forEach((group) => {
        const td = this.quill.scroll.create(MergedTableCell.blotName, { ...group.desc });
        group.paragraphs.forEach((p) => td.appendChild(p));
        if (td.children.length === 0) {
          td.appendChild(this.quill.scroll.create(ParagraphBlot.blotName));
        }
        const targetRow = newRows[group.desc.row];
        if (targetRow) targetRow.appendChild(td);
      });

      const first = fragments[0];
      first.parent.insertBefore(newTable, first);

      // Remove the empty leftover paragraph(s) the ingestion quirk leaves
      // between the first and last fragment.
      const firstEl = first.domNode;
      const lastEl = fragments[fragments.length - 1].domNode;
      childrenArray(this.quill.scroll).forEach((child) => {
        if (!(child instanceof ParagraphBlot)) return;
        if (child.domNode.textContent !== '') return;
        const pEl = child.domNode;
        const afterFirst = firstEl.compareDocumentPosition(pEl) & Node.DOCUMENT_POSITION_FOLLOWING;
        const beforeLast = pEl.compareDocumentPosition(lastEl) & Node.DOCUMENT_POSITION_FOLLOWING;
        if (afterFirst && beforeLast) child.remove();
      });

      fragments.forEach((fragment) => fragment.remove());
      try {
        this.quill.scroll.optimize();
      } catch {
        // best-effort settlement; grid reads live attributes
      }
    }

    /**
     * Rebuild one TABLE's rows/cells from the live TD blots, moving the
     * actual paragraph blots (and therefore inline formats/embeds) instead
     * of serializing content to strings.
     */
    reconcileTable(table) {
      const grid = this.getGrid(table);
      if (this.isCanonicalTable(table, grid)) return false;

      const body = table.children && table.children.head;
      if (!body) return false;

      // Collect every TD under the table and group its paragraph blots by
      // cellId, preserving first-seen (anchor row-major) order.
      const tdBlots = table.descendants((blot) => {
        return !!blot && blot.statics && blot.statics.blotName === 'table';
      });
      const groups = new Map();
      for (const td of tdBlots) {
        const desc = td.descriptor ? td.descriptor() : descriptorFromElement(td.domNode);
        if (!desc) continue;
        let group = groups.get(desc.cellId);
        if (!group) {
          group = { desc, paragraphs: [] };
          groups.set(desc.cellId, group);
        }
        const tdChildren = childrenArray(td);
        const paragraphs = tdChildren.filter((child) => child instanceof ParagraphBlot);
        if (paragraphs.length === 0) {
          // Loose inline content (should have been routed, but stay safe):
          // wrap it in a new paragraph by moving children.
          const paragraph = this.quill.scroll.create(ParagraphBlot.blotName);
          tdChildren.forEach((child) => paragraph.appendChild(child));
          td.appendChild(paragraph);
          group.paragraphs.push(paragraph);
        } else {
          paragraphs.forEach((p) => group.paragraphs.push(p));
        }
      }
      if (groups.size === 0) return false;

      const groupList = [...groups.values()].sort((a, b) => {
        return a.desc.row - b.desc.row || a.desc.col - b.desc.col;
      });

      let rows = 0;
      let cols = 0;
      groupList.forEach((g) => {
        rows = Math.max(rows, g.desc.row + g.desc.rowspan);
        cols = Math.max(cols, g.desc.col + g.desc.colspan);
      });
      const tableId = groupList[0].desc.tableId;
      if (table.domNode.getAttribute('data-table-id') !== tableId) {
        table.domNode.setAttribute('data-table-id', tableId);
      }

      // Build fresh canonical rows and anchor cells.
      const newRows = [];
      for (let r = 0; r < rows; r += 1) {
        const tr = this.quill.scroll.create(MergedTableRow.blotName);
        newRows.push(tr);
      }
      for (const group of groupList) {
        const desc = { ...group.desc };
        const td = this.quill.scroll.create(MergedTableCell.blotName, desc);
        // Move the complete paragraphs (empty ones included) in order.
        group.paragraphs.forEach((p) => {
          td.appendChild(p);
        });
        if (td.children.length === 0) {
          const paragraph = this.quill.scroll.create(ParagraphBlot.blotName);
          td.appendChild(paragraph);
        }
        const targetRow = newRows[desc.row];
        if (targetRow) targetRow.appendChild(td);
      }

      // Replace the old rows inside the existing tbody.
      const oldRows = body.children ? body.children.map((row) => row) : [];
      const ref = oldRows[0] || null;
      newRows.forEach((tr) => body.insertBefore(tr, ref));
      oldRows.forEach((tr) => tr.remove());

      // Let Parchment settle break blots / allowed children.
      try {
        table.optimize();
      } catch {
        // optimize is best-effort here; grid reads use live attributes.
      }
      return true;
    }

    // ---- merge ------------------------------------------------------------

    /**
     * Merge the half-open rectangle [top,bottom) x [left,right).
     * Returns true on success; false (with no state change) for invalid
     * rectangles, boundary cuts through spans, out-of-range or malformed
     * grids.
     */
    mergeCells(table, rect) {
      const resolved = this.resolveTable(table);
      if (!resolved || !rect || typeof rect !== 'object') return false;
      const { top, left, bottom, right } = rect;
      if (![top, left, bottom, right].every((v) => typeof v === 'number' && Number.isFinite(v))) {
        return false;
      }
      if (![top, left, bottom, right].every(Number.isInteger)) return false;
      if (top < 0 || left < 0 || bottom <= top || right <= left) return false;

      const grid = this.getGrid(resolved);
      if (!grid.valid) return false;
      if (bottom > grid.rows || right > grid.cols) return false;

      // Every anchor touched by the rectangle must be fully contained; a
      // partial intersection means the boundary cuts an existing span.
      const contained = [];
      for (const anchor of grid.anchors) {
        const aTop = anchor.row;
        const aLeft = anchor.col;
        const aBottom = anchor.row + anchor.rowspan;
        const aRight = anchor.col + anchor.colspan;
        const intersects = aTop < bottom && aBottom > top && aLeft < right && aRight > left;
        if (!intersects) continue;
        const fullyInside = aTop >= top && aBottom <= bottom && aLeft >= left && aRight <= right;
        if (!fullyInside) return false;
        contained.push(anchor);
      }
      if (contained.length < 2) return false;

      // The owner of the top-left logical position is the kept cell.
      const keeperCellId = grid.slots[top][left];
      const keeper = contained.find((a) => a.cellId === keeperCellId);
      if (!keeper || keeper.row !== top || keeper.col !== left) return false;

      // Plan the paragraph move in anchor row-major order.
      const ordered = [...contained].sort((a, b) => {
        return a.row - b.row || a.col - b.col;
      });
      const keeperTd = keeper.td;
      const mergedDesc = {
        tableId: keeper.tableId,
        cellId: keeper.cellId,
        row: top,
        col: left,
        rowspan: bottom - top,
        colspan: right - left,
      };

      // ---- mutation (only reached after full validation) ----
      try {
        for (const anchor of ordered) {
          if (anchor.cellId === keeper.cellId) continue;
          const sourceTd = anchor.td;
          const paragraphs = childrenArray(sourceTd)
            .filter((child) => child instanceof ParagraphBlot);
          paragraphs.forEach((p) => {
            keeperTd.appendChild(p);
          });
          sourceTd.remove();
        }
        writeDescriptor(keeperTd.domNode, mergedDesc);
        keeperTd._mtDesc = mergedDesc;

        this.settleAfterStructuralChange(keeperTd, mergedDesc);
        return true;
      } catch (err) {
        // eslint-disable-next-line no-console
        console.error('[merged-table] merge failed', err);
        return false;
      }
    }

    // ---- split ------------------------------------------------------------

    /**
     * Split the merged cell owning logical position (row, col) into 1x1
     * cells. The top-left anchor keeps all current content and its cellId;
     * every other position gets a fresh empty 1x1 cell with a new id.
     * A 1x1 cell returns false.
     */
    splitCell(table, row, col) {
      const resolved = this.resolveTable(table);
      if (!resolved) return false;
      if (!isNonNegInt(row) || !isNonNegInt(col)) return false;

      const grid = this.getGrid(resolved);
      if (!grid.valid) return false;
      if (row >= grid.rows || col >= grid.cols) return false;

      const cellId = grid.slots[row][col];
      const anchor = grid.anchors.find((a) => a.cellId === cellId);
      if (!anchor) return false;
      if (anchor.rowspan === 1 && anchor.colspan === 1) return false;

      const { tableId } = anchor;
      const ar = anchor.row;
      const ac = anchor.col;
      const rs = anchor.rowspan;
      const cs = anchor.colspan;
      const keeperTd = anchor.td;

      try {
        // Keeper becomes a plain 1x1 cell at its anchor position and keeps
        // all its paragraphs and its cellId.
        const keeperDesc = { tableId, cellId: anchor.cellId, row: ar, col: ac, rowspan: 1, colspan: 1 };
        writeDescriptor(keeperTd.domNode, keeperDesc);
        keeperTd._mtDesc = keeperDesc;

        const body = resolved.children && resolved.children.head;
        const trs = body.children.map((tr) => tr);

        // Create the new empty cells for every other covered position.
        for (let r = ar; r < ar + rs; r += 1) {
          const tr = trs[r];
          if (!tr) continue;
          for (let c = ac; c < ac + cs; c += 1) {
            if (r === ar && c === ac) continue;
            const desc = {
              tableId,
              cellId: newId('cell'),
              row: r,
              col: c,
              rowspan: 1,
              colspan: 1,
            };
            const td = this.quill.scroll.create(MergedTableCell.blotName, desc);
            const paragraph = this.quill.scroll.create(ParagraphBlot.blotName);
            td.appendChild(paragraph);
            this.insertCellInRow(tr, td, c);
          }
        }

        this.settleAfterStructuralChange(keeperTd, keeperDesc);
        return true;
      } catch (err) {
        // eslint-disable-next-line no-console
        console.error('[merged-table] split failed', err);
        return false;
      }
    }

    insertCellInRow(tr, td, col) {
      let ref = null;
      let cur = tr.children.head;
      while (cur) {
        const d = cur.descriptor ? cur.descriptor() : descriptorFromElement(cur.domNode);
        if (d && d.col > col) {
          ref = cur;
          break;
        }
        cur = cur.next;
      }
      tr.insertBefore(td, ref);
    }

    /** Move the silent caret into the anchor cell at logical (r, c). */
    caretInCellAt(table, r, c) {
      try {
        const body = table && table.children && table.children.head;
        if (!body || !body.children) return;
        const rows = childrenArray(body);
        const tr = rows[Math.max(0, Math.min(r, rows.length - 1))];
        if (!tr) return;
        const tds = childrenArray(tr);
        const td = tds.find((cell) => {
          const d = cell.descriptor ? cell.descriptor() : null;
          return d && d.col === c;
        }) || tds[0];
        if (!td) return;
        const paragraph = childrenArray(td).find((child) => child instanceof ParagraphBlot);
        if (paragraph) {
          this.quill.setSelection(paragraph.offset(this.quill.scroll), 0, Quill.sources.SILENT);
        }
      } catch {
        // caret restoration is best-effort
      }
    }

    /**
     * Remove empty top-level paragraphs left after a table-bearing ingest
     * (the cleared editor's bootstrap line / render-block split leftovers).
     * Paragraphs inside cells and non-empty top-level blocks are untouched;
     * an intentional empty separator between two tables is not trailing and
     * is preserved.
     */
    removeTrailingEmptyParagraphs() {
      try {
        const scrollChildren = childrenArray(this.quill.scroll);
        for (let i = scrollChildren.length - 1; i >= 0; i -= 1) {
          const child = scrollChildren[i];
          if (!(child instanceof ParagraphBlot)) break; // last block is a table/embed
          if (child.domNode && child.domNode.textContent !== '') break;
          child.remove();
        }
      } catch {
        // cleanup is best-effort
      }
    }

    /**
     * Quill's Block blots memoize their Delta (`cache.delta`) and only
     * invalidate it through their own editing methods. Our structural
     * operations move paragraph blots between cells and rewrite cell
     * descriptors directly, so clear every paragraph cache before Quill
     * recomputes the document Delta.
     */
    invalidateBlockCaches() {
      try {
        this.quill.scroll.descendants(ParagraphBlot).forEach((paragraph) => {
          if (paragraph.cache) paragraph.cache = {};
        });
      } catch {
        // cache invalidation is best-effort
      }
    }

    /**
     * Flush observer mutations through Quill's update pipeline so the editor
     * Delta is recomputed and exactly one history step is recorded. We must
     * not call scroll.optimize() beforehand: Parchment's optimize drains
     * the MutationObserver records, which would make the following update
     * emit no SCROLL_UPDATE and leave history empty.
     */
    settleAfterStructuralChange(keeperTd) {
      this.invalidateBlockCaches();
      this.quill.update(Quill.sources.USER);
      // Place the caret at the start of the kept cell's first paragraph
      // silently; history retains the pre-operation selection for undo.
      try {
        const firstParagraph = childrenArray(keeperTd)
          .find((child) => child instanceof ParagraphBlot);
        if (firstParagraph) {
          const index = firstParagraph.offset(this.quill.scroll);
          this.quill.setSelection(index, 0, Quill.sources.SILENT);
        }
      } catch {
        // selection is best-effort (e.g. non-browser DOM)
      }
    }

    // ---- stock balance / row-column operations ----------------------------

    /**
     * The stock cell-filling logic appends missing TDs to every row based on
     * raw child counts. For span tables the covered slots are owned by
     * spanning anchors, so that would create bogus cells. Reconciliation is
     * the only balancing we need and it never invents owners.
     */
    balanceTables() {
      this.reconcileAll();
    }

    hasSpanTable(table) {
      const grid = this.getGrid(table);
      // Row/column add/remove is only implemented for plain (all-1x1)
      // tables. Refuse also on a malformed/non-canonical grid rather than
      // risking the span structure.
      return !grid.valid || grid.anchors.some((a) => a.rowspan > 1 || a.colspan > 1);
    }

    insertTable(rows, columns) {
      const range = this.currentRange();
      const rowCount = Math.max(1, Number.isInteger(rows) ? rows : 1);
      const colCount = Math.max(1, Number.isInteger(columns) ? columns : 1);
      const tableId = newId('tbl');
      const DeltaCtor = Quill.import('delta');
      const tableDelta = new DeltaCtor();
      for (let r = 0; r < rowCount; r += 1) {
        for (let c = 0; c < colCount; c += 1) {
          tableDelta.insert('\n', {
            table: {
              tableId,
              cellId: newId('cell'),
              row: r,
              col: c,
              rowspan: 1,
              colspan: 1,
            },
          });
        }
      }

      // Insert the table at the current cursor position by splicing its Delta
      // into the current document and re-ingesting through the robust
      // setContents path (which performs grid reconciliation).
      const index = range ? range.index : 0;
      const current = this.quill.getContents();
      const combined = new DeltaCtor();
      current.slice(0, index).ops.forEach((op) => combined.push(op));
      tableDelta.ops.forEach((op) => combined.push(op));
      current.slice(index).ops.forEach((op) => combined.push(op));
      this.quill.setContents(combined, Quill.sources.API);
      this.reconcileAll();
      try {
        const firstCell = this.quill.root.querySelector('td[data-cell-id]');
        if (firstCell) {
          const paragraph = firstCell.querySelector('p');
          const blot = paragraph && Quill.find(paragraph);
          if (blot) this.quill.setSelection(blot.offset(this.quill.scroll), 0, Quill.sources.SILENT);
        }
      } catch {
        // selection best-effort
      }
      return true;
    }

    insertRow(offset) {
      const range = this.currentRange();
      if (!range) return false;
      const [table, row] = this.getTable(range);
      if (!table || !row) return false;
      if (this.hasSpanTable(table)) return false; // explicit refusal for span tables

      const grid = this.getGrid(table);
      const currentRow = grid.anchors.find((a) => a.td === row.children.head)?.row
        ?? row.rowOffset();
      const targetRow = currentRow + (offset === 0 ? 0 : 1);
      const colCount = grid.cols;
      const tableId = grid.anchors[0]?.tableId || newId('tbl');

      const body = table.children.head;
      const trs = body.children.map((tr) => tr);
      const newTr = this.quill.scroll.create(MergedTableRow.blotName);
      for (let c = 0; c < colCount; c += 1) {
        const td = this.quill.scroll.create(MergedTableCell.blotName, {
          tableId,
          cellId: newId('cell'),
          row: targetRow,
          col: c,
          rowspan: 1,
          colspan: 1,
        });
        td.appendChild(this.quill.scroll.create(ParagraphBlot.blotName));
        newTr.appendChild(td);
      }
      const ref = trs[targetRow] || null;
      body.insertBefore(newTr, ref);

      // Shift row coordinates of existing rows at/after the insertion.
      grid.anchors.forEach((a) => {
        if (a.row >= targetRow) {
          const next = { ...a, row: a.row + 1 };
          writeDescriptor(a.td.domNode, next);
        }
      });

      this.settleAfterStructuralChange(newTr.children.head, null);
      return true;
    }

    deleteRow() {
      const range = this.currentRange();
      if (!range) return false;
      const [table, row] = this.getTable(range);
      if (!table || !row) return false;
      if (this.hasSpanTable(table)) return false;

      const grid = this.getGrid(table);
      const rowIndex = bodyRowIndex(table, row);
      const remainingRows = grid.rows - 1;
      row.remove();
      grid.anchors.forEach((a) => {
        if (a.row > rowIndex) {
          const next = { ...a, row: a.row - 1 };
          writeDescriptor(a.td.domNode, next);
        }
      });
      this.quill.update(Quill.sources.USER);
      this.caretInCellAt(table, Math.min(rowIndex, Math.max(0, remainingRows)), 0);
      return true;
    }

    insertColumn(offset) {
      const range = this.currentRange();
      if (!range) return false;
      const [table, row, cell] = this.getTable(range);
      if (!table || !cell) return false;
      if (this.hasSpanTable(table)) return false;

      const grid = this.getGrid(table);
      const currentCol = cell.descriptor ? cell.descriptor().col : cell.cellOffset();
      const targetCol = currentCol + (offset === 0 ? 0 : 1);
      const currentRowIndex = bodyRowIndex(table, row);
      const rowCount = grid.rows;
      const tableId = grid.anchors[0]?.tableId || newId('tbl');
      const body = table.children.head;
      const trs = body.children.map((tr) => tr);

      trs.forEach((tr, r) => {
        const td = this.quill.scroll.create(MergedTableCell.blotName, {
          tableId,
          cellId: newId('cell'),
          row: r,
          col: targetCol,
          rowspan: 1,
          colspan: 1,
        });
        td.appendChild(this.quill.scroll.create(ParagraphBlot.blotName));
        this.insertCellInRow(tr, td, targetCol);
      });

      grid.anchors.forEach((a) => {
        if (a.col >= targetCol) {
          const next = { ...a, col: a.col + 1 };
          writeDescriptor(a.td.domNode, next);
        }
      });
      void rowCount;
      this.quill.update(Quill.sources.USER);
      this.caretInCellAt(table, currentRowIndex, targetCol);
      return true;
    }

    deleteColumn() {
      const range = this.currentRange();
      if (!range) return false;
      const [table, row, cell] = this.getTable(range);
      if (!table || !cell) return false;
      if (this.hasSpanTable(table)) return false;

      const grid = this.getGrid(table);
      const colIndex = cell.descriptor ? cell.descriptor().col : cell.cellOffset();
      const rowIndex = row ? bodyRowIndex(table, row) : 0;
      const remainingCols = grid.cols - 1;
      const targetCells = grid.anchors.filter((a) => a.col === colIndex);
      targetCells.forEach((a) => a.td.remove());
      grid.anchors.forEach((a) => {
        if (a.col > colIndex) {
          const next = { ...a, col: a.col - 1 };
          writeDescriptor(a.td.domNode, next);
        }
      });
      this.quill.update(Quill.sources.USER);
      this.caretInCellAt(table, rowIndex, Math.min(colIndex, Math.max(0, remainingCols)));
      return true;
    }

    // ---- keyboard integration --------------------------------------------

    patchKeyboardBindings() {
      const keyboard = this.quill.keyboard;
      if (!keyboard || !keyboard.bindings) return;
      const replace = (key, match, handler) => {
        const list = keyboard.bindings[key];
        if (!Array.isArray(list)) return;
        list.forEach((binding) => {
          if (match(binding)) binding.handler = handler;
        });
      };
      // Enter inside an enhanced cell should split the current paragraph
      // (the generic Enter handler carries the table descriptor forward),
      // not run the stock one-paragraph table navigation.
      replace(
        'Enter',
        (b) => Array.isArray(b.format) && b.format.includes('table'),
        () => true,
      );
      // Arrow navigation assumes the stock TD-is-a-block model; fall back to
      // native caret movement inside the multi-paragraph cell.
      replace('ArrowUp', (b) => Array.isArray(b.format) && b.format.includes('table'), () => true);
      replace('ArrowDown', (b) => Array.isArray(b.format) && b.format.includes('table'), () => true);
      // Tab moves to the next line; leave the stock handler (it resolves the
      // next paragraph/cell offset) but guard against missing helpers.
      replace('Tab', (b) => Array.isArray(b.format) && b.format.includes('table'), (range, context) => {
        try {
          const line = context.line;
          if (line && typeof line.offset === 'function') {
            this.quill.setSelection(line.offset(this.quill.scroll) + line.length(), 0, Quill.sources.USER);
          }
        } catch {
          return true;
        }
        return false;
      });
    }
  }

  // Replace the registered table module so editors created after register
  // instantiate the extended implementation.
  Quill.register({ 'modules/table': MergedTableModule }, true);

  // Route history undo/redo through the canonical contents ingestion so
  // structural table steps (merge/split) reconstruct the exact cell grid,
  // cell ids and paragraphs instead of going through the incremental Delta
  // applier, which treats a table-format newline as a top-level cell blot.
  // The History stack, one-step semantics and selection restore are kept.
  const HistoryModule = Quill.import('modules/history');
  if (HistoryModule && HistoryModule.prototype && !HistoryModule.prototype.__mtChangePatched) {
    const originalChange = HistoryModule.prototype.change;
    HistoryModule.prototype.change = function patchedHistoryChange(source, dest) {
      if (this.stack[source].length === 0) return;
      const item = this.stack[source].pop();
      if (!item) return;
      const base = this.quill.getContents();
      const inverseDelta = item.delta.invert(base);
      const transformRange = (range, delta) => {
        if (!range) return range;
        return {
          index: delta.transformPosition(range.index),
          length: range.length || 0,
        };
      };
      this.stack[dest].push({
        delta: inverseDelta,
        range: transformRange(item.range, inverseDelta),
      });
      this.lastRecorded = 0;
      this.ignoreChange = true;
      try {
        // Compose the stored inverse/forward change onto the current Delta
        // and re-ingest the resulting document through the patched
        // setContents path (legacy conversion + grid reconciliation).
        const target = base.compose(item.delta);
        this.quill.setContents(target, Quill.sources.USER);
      } finally {
        this.ignoreChange = false;
      }
      this.restoreSelection(item);
    };
    HistoryModule.prototype.__mtChangePatched = true;
    void originalChange;
  }

  // Transparently convert legacy string-format Deltas on setContents and
  // route table-bearing contents through a deterministic ingest + reconcile
  // path. Quill's stock setContents performs a final trailing-newline
  // deletion that can cascade into a Container-based table cell when the
  // first/last rendered blocks are empty table cells; the explicit clear +
  // insertContents + reconciliation below avoids that loss.
  const proto = Quill.prototype;
  if (!proto.__mtSetContentsPatched) {
    const originalSetContents = proto.setContents;
    proto.setContents = function patchedSetContents(delta, source) {
      let normalized = delta;
      try {
        const ops = delta && Array.isArray(delta.ops) ? delta.ops : Array.isArray(delta) ? delta : null;
        const looksLegacy = !!ops && ops.some((op) => op && op.attributes && typeof op.attributes.table === 'string');
        if (looksLegacy) {
          normalized = normalizeLegacyDelta(Quill, delta);
        }
      } catch (err) {
        // eslint-disable-next-line no-console
        console.error('[merged-table] legacy normalization failed', err);
      }

      const normalizedOps = normalized && Array.isArray(normalized.ops)
        ? normalized.ops
        : Array.isArray(normalized) ? normalized : null;
      const hasTable = !!normalizedOps && normalizedOps.some(
        (op) => op && op.attributes && op.attributes.table != null,
      );

      if (!hasTable) {
        return originalSetContents.call(this, delta, source);
      }

      try {
        const DeltaCtor = Quill.import('delta');
        const ingestDelta = normalized instanceof DeltaCtor
          ? normalized
          : new DeltaCtor(normalized);
        // Clear the current document, then run Quill's render-block ingestion.
        this.editor.deleteText(0, this.getLength());
        this.editor.insertContents(0, ingestDelta);
        const tableModule = this.getModule && this.getModule('table');
        if (tableModule && typeof tableModule.reconcileAll === 'function') {
          tableModule.reconcileAll();
          if (typeof tableModule.removeTrailingEmptyParagraphs === 'function') {
            tableModule.removeTrailingEmptyParagraphs();
          }
          if (typeof tableModule.invalidateBlockCaches === 'function') {
            tableModule.invalidateBlockCaches();
          }
        }
        this.update(Quill.sources.SILENT);
        return this.getContents();
      } catch (err) {
        // Fall back to the stock path if our robust ingest ever fails.
        // eslint-disable-next-line no-console
        console.error('[merged-table] robust setContents failed, falling back', err);
        const result = originalSetContents.call(this, normalized || delta, source);
        try {
          const tableModule = this.getModule && this.getModule('table');
          if (tableModule && typeof tableModule.reconcileAll === 'function') {
            tableModule.reconcileAll();
            this.update(Quill.sources.SILENT);
          }
        } catch (reErr) {
          // eslint-disable-next-line no-console
          console.error('[merged-table] fallback reconcile failed', reErr);
        }
        return result;
      }
    };
    proto.__mtSetContentsPatched = true;
  }

  const api = {
    MergedTableCell,
    MergedTableRow,
    MergedTableModule,
    normalizeLegacyDelta: (delta) => normalizeLegacyDelta(Quill, delta),
  };
  Quill[EXT_FLAG] = api;
  return api;
}

function bodyRowIndex(table, row) {
  const body = table.children && table.children.head;
  if (!body || !body.children) return 0;
  return body.children.indexOf(row);
}

export default register;
