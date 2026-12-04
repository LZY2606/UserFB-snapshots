/**
 * tests/feature-cases.mjs
 *
 * Feature cases for the optional merged-table extension.
 *
 * Exports:
 *   async run(check, api)
 *     check(condition: boolean, message: string)  // real assertion sink
 *     api = { Quill, createEditor }               // createEditor(container)
 *
 * The same file is executed by task_support/feature.html in headless Chrome
 * and can be driven by a Node + jsdom harness for fast iteration.
 */

const doc = globalThis.document;
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

function descriptor(tableId, cellId, row, col, rowspan = 1, colspan = 1) {
  return { tableId, cellId, row, col, rowspan, colspan };
}

export async function run(check, api) {
  const { Quill, createEditor } = api;
  const Delta = Quill.import('delta');

  let editorSeq = 0;
  function makeEditor() {
    const host = doc.createElement('div');
    host.setAttribute('data-test-editor', String(++editorSeq));
    host.style.width = '820px';
    doc.body.appendChild(host);
    const q = createEditor(host);
    if (q.history && typeof q.history.clear === 'function') q.history.clear();
    return q;
  }

  function tableModule(q) {
    return q.getModule('table');
  }

  function tableElement(q) {
    return q.root.querySelector('table');
  }

  function gridOf(q, table) {
    return tableModule(q).getGrid(table || tableElement(q));
  }

  function setDelta(q, build) {
    const delta = new Delta();
    build(delta);
    q.setContents(delta);
    return tableModule(q);
  }

  function paragraph(delta, desc, parts) {
    for (const part of parts || []) {
      if (part.image) {
        delta.insert({ image: part.image });
      } else {
        delta.insert(part.text, part.attrs || undefined);
      }
    }
    delta.insert('\n', { table: desc });
  }

  function gridSummary(q) {
    const el = tableElement(q);
    if (!el) return null;
    const g = gridOf(q, el);
    return {
      valid: g.valid,
      rows: g.rows,
      cols: g.cols,
      slots: g.slots.map((row) => row.slice()),
      anchors: g.anchors.map((a) => ({
        tableId: a.tableId,
        cellId: a.cellId,
        row: a.row,
        col: a.col,
        rowspan: a.rowspan,
        colspan: a.colspan,
      })),
    };
  }

  function cellParagraphs(q, cellId) {
    const td = q.root.querySelector(`td[data-cell-id="${cellId}"]`);
    if (!td) return null;
    return Array.from(td.querySelectorAll('p')).map((p) => p.textContent);
  }

  function descriptorAttrs(q) {
    return q.getContents()
      .ops.filter((op) => op.attributes && op.attributes.table && typeof op.attributes.table === 'object')
      .map((op) => ({ ...op.attributes.table }));
  }

  function snapshot(q) {
    return JSON.stringify({ delta: q.getContents().ops, grid: gridSummary(q) });
  }

  function setCaretInCell(q, cellId, paragraphIndex = 0, offsetInText = 0) {
    const td = q.root.querySelector(`td[data-cell-id="${cellId}"]`);
    const paragraphs = td.querySelectorAll('p');
    const p = paragraphs[Math.min(paragraphIndex, paragraphs.length - 1)];
    const blot = Quill.find(p);
    const base = blot.offset(q.scroll);
    q.setSelection(base + 1 + offsetInText, 0, Quill.sources.API);
    return q.getSelection() ? q.getSelection().index : base + 1;
  }

  const PNG_1PX =
    'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==';

  // ------------------------------------------------------------------
  // 1. Grid basics: dimensions, slots ownership, DOM anchors, argument
  //    forms (DOM element vs live blot).
  // ------------------------------------------------------------------
  {
    const q = makeEditor();
    const t = tableModule(q);
    setDelta(q, (d) => {
      paragraph(d, descriptor('T1', 'A00', 0, 0), [{ text: '00' }]);
      paragraph(d, descriptor('T1', 'A01', 0, 1), [{ text: '01' }]);
      paragraph(d, descriptor('T1', 'A02', 0, 2), [{ text: '02' }]);
      paragraph(d, descriptor('T1', 'A10', 1, 0), [{ text: '10' }]);
      paragraph(d, descriptor('T1', 'A11', 1, 1), [{ text: '11' }]);
      paragraph(d, descriptor('T1', 'A12', 1, 2), [{ text: '12' }]);
    });

    check(q.root.querySelectorAll('table').length === 1, 'one table rendered');
    check(q.root.querySelectorAll('tr').length === 2, 'two rows rendered');
    check(q.root.querySelectorAll('td').length === 6, 'six anchor cells rendered');
    check(q.root.querySelector('td').querySelectorAll('p').length === 1, 'each plain cell has one paragraph');

    const el = tableElement(q);
    const g = t.getGrid(el);
    check(g.valid === true, 'grid is valid');
    check(g.rows === 2 && g.cols === 3, 'grid dimensions 2x3');
    check(JSON.stringify(g.slots) === JSON.stringify([
      ['A00', 'A01', 'A02'],
      ['A10', 'A11', 'A12'],
    ]), 'slots map every logical position to its cellId');
    check(new Set(g.anchors.map((a) => a.cellId)).size === 6, 'six unique cellIds');
    check(g.anchors.every((a) => a.tableId === 'T1'), 'all anchors share tableId');

    const blot = Quill.find(el);
    const gFromBlot = t.getGrid(blot);
    check(JSON.stringify(gFromBlot.slots) === JSON.stringify(g.slots), 'getGrid accepts the live table blot');
    const gFromDom = t.getGrid(el);
    check(JSON.stringify(gFromDom.slots) === JSON.stringify(g.slots), 'getGrid accepts the TABLE DOM element via Quill.find');
  }

  // ------------------------------------------------------------------
  // 2. Horizontal merge keeps the top-left id, concatenates paragraphs
  //    in row-major order and updates the persisted descriptor.
  // ------------------------------------------------------------------
  {
    const q = makeEditor();
    const t = tableModule(q);
    setDelta(q, (d) => {
      paragraph(d, descriptor('TH', 'H00', 0, 0), [{ text: 'Left' }]);
      paragraph(d, descriptor('TH', 'H01', 0, 1), [{ text: 'Right' }]);
      paragraph(d, descriptor('TH', 'H02', 0, 2), [{ text: 'Top' }]);
      paragraph(d, descriptor('TH', 'H10', 1, 0), [{ text: 'Bottom-Left' }]);
      paragraph(d, descriptor('TH', 'H11', 1, 1), [{ text: 'Bottom-Mid' }]);
      paragraph(d, descriptor('TH', 'H12', 1, 2), [{ text: 'Bottom-Right' }]);
    });

    const el = tableElement(q);
    const selIndex = setCaretInCell(q, 'H00');
    const historyBefore = q.history.stack.undo.length;
    const ok = t.mergeCells(el, { top: 0, left: 0, bottom: 1, right: 2 });
    check(ok === true, 'horizontal merge of two complete cells returns true');
    check(q.history.stack.undo.length === historyBefore + 1, 'merge creates exactly one history step');

    const g = gridOf(q, el);
    check(JSON.stringify(g.slots) === JSON.stringify([
      ['H00', 'H00', 'H02'],
      ['H10', 'H11', 'H12'],
    ]), 'horizontal merge slots updated');
    const keeper = q.root.querySelector('td[data-cell-id="H00"]');
    check(!!keeper, 'top-left cellId H00 retained on the anchor TD');
    check(keeper.getAttribute('colspan') === '2', 'keeper TD has colspan=2 in DOM');
    check(keeper.getAttribute('data-colspan') === '2', 'keeper descriptor colspan=2');
    check(!q.root.querySelector('td[data-cell-id="H01"]'), 'merged-away H01 TD removed');
    check(q.root.querySelectorAll('tr').length === 2, 'all rows remain in DOM');
    check(JSON.stringify(cellParagraphs(q, 'H00')) === JSON.stringify(['Left', 'Right']),
      'paragraphs moved in anchor row-major order, empty-free content preserved');

    const attrs = descriptorAttrs(q);
    const mergedParas = attrs.filter((a) => a.cellId === 'H00');
    check(mergedParas.length === 2, 'both merged paragraphs repeat the same descriptor');
    check(mergedParas.every((a) => a.row === 0 && a.col === 0 && a.rowspan === 1 && a.colspan === 2 && a.tableId === 'TH'),
      'merged paragraph descriptor is the half-open rectangle');
    check(attrs.some((a) => a.cellId === 'H02' && a.colspan === 1), 'unrelated cell descriptors untouched');
    check(q.getSelection() != null, 'selection remains available after merge');
    void selIndex;
  }

  // ------------------------------------------------------------------
  // 3. Vertical merge + covered rows retained (and whole-table merge).
  // ------------------------------------------------------------------
  {
    const q = makeEditor();
    const t = tableModule(q);
    setDelta(q, (d) => {
      paragraph(d, descriptor('TV', 'V00', 0, 0), [{ text: 'V-TL' }]);
      paragraph(d, descriptor('TV', 'V01', 0, 1), [{ text: 'V-TR' }]);
      paragraph(d, descriptor('TV', 'V10', 1, 0), [{ text: 'V-BL' }]);
      paragraph(d, descriptor('TV', 'V11', 1, 1), [{ text: 'V-BR' }]);
    });
    const el = tableElement(q);
    const ok = t.mergeCells(el, { top: 0, left: 0, bottom: 2, right: 1 });
    check(ok === true, 'vertical merge of two complete cells returns true');
    const g = gridOf(q, el);
    check(JSON.stringify(g.slots) === JSON.stringify([
      ['V00', 'V01'],
      ['V00', 'V11'],
    ]), 'vertical merge slots updated');
    const keeper = q.root.querySelector('td[data-cell-id="V00"]');
    check(keeper.getAttribute('rowspan') === '2', 'vertical keeper TD has rowspan=2');
    check(q.root.querySelectorAll('tr').length === 2, 'covered row still present in DOM');
    const secondRowTds = q.root.querySelectorAll('tr')[1].querySelectorAll('td');
    check(secondRowTds.length === 1 && secondRowTds[0].getAttribute('data-cell-id') === 'V11',
      'covered row keeps its non-merged cell');
    check(JSON.stringify(cellParagraphs(q, 'V00')) === JSON.stringify(['V-TL', 'V-BL']),
      'vertical merge moves both paragraphs');
  }

  {
    const q = makeEditor();
    const t = tableModule(q);
    const ids = [];
    setDelta(q, (d) => {
      for (let r = 0; r < 3; r += 1) {
        for (let c = 0; c < 3; c += 1) {
          const id = `W${r}${c}`;
          ids.push(id);
          paragraph(d, descriptor('TW', id, r, c), [{ text: `cell-${r}-${c}` }]);
        }
      }
    });
    const el = tableElement(q);
    const ok = t.mergeCells(el, { top: 0, left: 0, bottom: 3, right: 3 });
    check(ok === true, 'whole-table merge returns true');
    const g = gridOf(q, el);
    check(g.rows === 3 && g.cols === 3 && g.valid, 'whole-table grid keeps logical 3x3 size');
    check(g.slots.every((row) => row.every((v) => v === 'W00')), 'every position owned by W00');
    check(g.anchors.length === 1 && g.anchors[0].cellId === 'W00', 'exactly one anchor cell after whole merge');
    check(q.root.querySelectorAll('td').length === 1, 'exactly one TD in DOM after whole merge');
    check(q.root.querySelectorAll('tr').length === 3, 'all three covered rows retained in DOM');
    check(Array.from(q.root.querySelectorAll('tr')).every((tr) => tr.querySelectorAll('td').length <= 1),
      'covered rows are preserved even when empty of anchor TDs');
    const keeper = q.root.querySelector('td[data-cell-id="W00"]');
    check(keeper.getAttribute('rowspan') === '3' && keeper.getAttribute('colspan') === '3',
      'whole-table keeper carries 3x3 span');
    check(keeper.querySelectorAll('p').length === 9, 'all nine cell paragraphs (including order) moved into the keeper');
    const texts = Array.from(keeper.querySelectorAll('p')).map((p) => p.textContent);
    check(texts[0] === 'cell-0-0' && texts[8] === 'cell-2-2', 'paragraph order is row-major');
    check(ids.length === 9, 'fixture had nine original ids');
  }

  // ------------------------------------------------------------------
  // 4. Multiple paragraphs + bold / link / inline image survive a merge
  //    as real blot nodes (never flattened to strings).
  // ------------------------------------------------------------------
  {
    const q = makeEditor();
    const t = tableModule(q);
    setDelta(q, (d) => {
      const rich = descriptor('TF', 'F00', 0, 0);
      paragraph(d, rich, [{ text: 'Plain paragraph' }]);
      paragraph(d, rich, [{ text: 'Bold paragraph', attrs: { bold: true } }]);
      paragraph(d, rich, [{ text: 'Linked paragraph', attrs: { link: 'https://example.com/merged' } }]);
      paragraph(d, rich, [{ image: PNG_1PX }]);
      paragraph(d, descriptor('TF', 'F01', 0, 1), [{ text: 'Right cell' }]);
      paragraph(d, descriptor('TF', 'F10', 1, 0), [{ text: 'Below' }]);
      paragraph(d, descriptor('TF', 'F11', 1, 1), [{ text: 'Corner' }]);
    });

    const before = q.getContents();
    check(before.ops.some((op) => op.attributes && op.attributes.bold === true), 'bold op present before merge');
    check(before.ops.some((op) => op.attributes && op.attributes.link === 'https://example.com/merged'),
      'link op present before merge');
    check(before.ops.some((op) => typeof op.insert === 'object' && op.insert.image), 'image embed op present before merge');
    check(q.root.querySelector('td[data-cell-id="F00"] strong') != null, 'bold rendered as <strong>');
    const anchor = q.root.querySelector('td[data-cell-id="F00"] a[href]');
    check(anchor != null && anchor.getAttribute('href').includes('example.com/merged'), 'link rendered as <a href>');
    check(q.root.querySelector('td[data-cell-id="F00"] img') != null, 'image rendered as <img>');

    const ok = t.mergeCells(tableElement(q), { top: 0, left: 0, bottom: 1, right: 2 });
    check(ok === true, 'merge of rich multi-paragraph cell succeeds');

    const keeper = q.root.querySelector('td[data-cell-id="F00"]');
    check(keeper.querySelectorAll('p').length === 5, 'four rich paragraphs plus the moved neighbour paragraph');
    check(keeper.querySelector('strong') != null && keeper.querySelector('strong').textContent === 'Bold paragraph',
      'bold inline formatting survived as a real node');
    const link = keeper.querySelector('a[href]');
    check(link != null && link.textContent === 'Linked paragraph' && link.getAttribute('href').includes('example.com/merged'),
      'link inline formatting survived with text and href');
    const img = keeper.querySelector('img');
    check(img != null && img.getAttribute('src') === PNG_1PX, 'inline image embed survived with its src');

    const after = q.getContents();
    check(after.ops.some((op) => op.attributes && op.attributes.bold === true), 'bold persists in Delta after merge');
    check(after.ops.some((op) => op.attributes && op.attributes.link === 'https://example.com/merged'),
      'link persists in Delta after merge');
    check(after.ops.some((op) => typeof op.insert === 'object' && op.insert.image === PNG_1PX),
      'image embed persists in Delta after merge');
  }

  // ------------------------------------------------------------------
  // 5. Legal merge that already contains a span; rejection of boundary
  //    cuts, out-of-range / non-integer / single-cell rectangles;
  //    1x1 split rejection; and no state/history/selection change on failure.
  // ------------------------------------------------------------------
  function spanFixture(q) {
    const t = tableModule(q);
    setDelta(q, (d) => {
      paragraph(d, descriptor('TS', 'S00', 0, 0, 1, 2), [{ text: 'Span top-left' }]);
      paragraph(d, descriptor('TS', 'S02', 0, 2), [{ text: 'Top right' }]);
      paragraph(d, descriptor('TS', 'S10', 1, 0), [{ text: 'Row1 c0' }]);
      paragraph(d, descriptor('TS', 'S11', 1, 1), [{ text: 'Row1 c1' }]);
      paragraph(d, descriptor('TS', 'S12', 1, 2), [{ text: 'Row1 c2' }]);
    });
    return t;
  }

  {
    const q = makeEditor();
    const t = spanFixture(q);
    const g0 = gridSummary(q);
    check(JSON.stringify(g0.slots) === JSON.stringify([
      ['S00', 'S00', 'S02'],
      ['S10', 'S11', 'S12'],
    ]), 'span fixture grid has the existing horizontal span');
    const ok = t.mergeCells(tableElement(q), { top: 0, left: 0, bottom: 1, right: 3 });
    check(ok === true, 'legal whole-top-row merge including an existing span succeeds');
    const g = gridOf(q);
    check(JSON.stringify(g.slots[0]) === JSON.stringify(['S00', 'S00', 'S00']),
      'merge over existing span unifies the whole top row under S00');
    const keeper = q.root.querySelector('td[data-cell-id="S00"]');
    check(keeper.getAttribute('colspan') === '3', 'result span is 1x3 keeping S00 id');
  }

  {
    const q = makeEditor();
    const t = spanFixture(q);
    const el = tableElement(q);
    setCaretInCell(q, 'S02');
    const selBefore = q.getSelection() ? q.getSelection().index : null;
    const before = snapshot(q);
    const undoBefore = q.history.stack.undo.length;

    const cut = t.mergeCells(el, { top: 0, left: 1, bottom: 1, right: 3 });
    check(cut === false, 'rectangle boundary cutting an existing colspan returns false');
    check(snapshot(q) === before, 'cut-through-span merge changes neither Delta nor grid');
    check(q.history.stack.undo.length === undoBefore, 'failed merge adds no history step');
    const selAfter = q.getSelection() ? q.getSelection().index : null;
    check(selAfter === selBefore, 'failed merge preserves selection');

    const plain = makeEditor();
    const pt = tableModule(plain);
    setDelta(plain, (d) => {
      paragraph(d, descriptor('TI', 'P00', 0, 0), [{ text: 'a' }]);
      paragraph(d, descriptor('TI', 'P01', 0, 1), [{ text: 'b' }]);
      paragraph(d, descriptor('TI', 'P10', 1, 0), [{ text: 'c' }]);
      paragraph(d, descriptor('TI', 'P11', 1, 1), [{ text: 'd' }]);
    });
    const pel = tableElement(plain);
    const pBefore = snapshot(plain);
    const invalidRects = [
      ['non-integer bottom', { top: 0, left: 0, bottom: 1.5, right: 2 }],
      ['non-integer left', { top: 0, left: 0.5, bottom: 1, right: 2 }],
      ['out of bounds bottom', { top: 0, left: 0, bottom: 3, right: 2 }],
      ['out of bounds right', { top: 0, left: 0, bottom: 2, right: 3 }],
      ['inverted range', { top: 1, left: 0, bottom: 1, right: 2 }],
      ['zero-width', { top: 0, left: 1, bottom: 2, right: 1 }],
      ['single cell', { top: 0, left: 0, bottom: 1, right: 1 }],
      ['negative coordinate', { top: -1, left: 0, bottom: 1, right: 2 }],
      ['missing rect', null],
      ['empty object', {}],
    ];
    for (const [label, rect] of invalidRects) {
      const result = pt.mergeCells(pel, rect);
      check(result === false, `invalid merge rejected: ${label}`);
      check(snapshot(plain) === pBefore, `invalid merge leaves state unchanged: ${label}`);
    }

    const splitOne = pt.splitCell(pel, 0, 0);
    check(splitOne === false, 'splitting a 1x1 cell returns false');
    check(snapshot(plain) === pBefore, '1x1 split changes nothing');
    check(plain.root.querySelectorAll('td').length === 4, 'still four cells after rejected split');

    const splitBadCoord = pt.splitCell(pel, 9, 9);
    check(splitBadCoord === false, 'split at out-of-grid coordinate returns false');
    check(pt.splitCell(pel, 0.5, 0) === false, 'split with non-integer coordinate returns false');
  }

  // ------------------------------------------------------------------
  // 6. Split: keeper keeps content + cellId; other positions become fresh
  //    empty 1x1 cells with new ids; splitting again is rejected.
  // ------------------------------------------------------------------
  {
    const q = makeEditor();
    const t = tableModule(q);
    setDelta(q, (d) => {
      const keeperDesc = descriptor('SP', 'M00', 0, 0);
      paragraph(d, keeperDesc, [{ text: 'Keeper line one' }]);
      paragraph(d, keeperDesc, [{ text: 'Keeper line two', attrs: { bold: true } }]);
      paragraph(d, descriptor('SP', 'M01', 0, 1), [{ text: 'Merged neighbour' }]);
      paragraph(d, descriptor('SP', 'M10', 1, 0), [{ text: 'Row two left' }]);
      paragraph(d, descriptor('SP', 'M11', 1, 1), [{ text: 'Row two right' }]);
    });
    const el = tableElement(q);
    check(t.mergeCells(el, { top: 0, left: 0, bottom: 1, right: 2 }) === true, 'setup merge for split');
    const mergedIds = gridSummary(q).anchors.map((a) => a.cellId);
    check(mergedIds.includes('M00') && !mergedIds.includes('M01'), 'setup merged away M01');

    const splitOk = t.splitCell(el, 0, 0);
    check(splitOk === true, 'split of merged cell returns true');

    const g = gridOf(q, el);
    check(g.rows === 2 && g.cols === 2 && g.valid, 'grid back to 2x2 after split');
    check(g.slots[0][0] === 'M00', 'top-left keeper retains its cellId');
    const newId = g.slots[0][1];
    check(typeof newId === 'string' && newId.length > 0 && newId !== 'M01' && newId !== 'M00',
      'other split position gets a fresh stable cellId');
    check(new Set(g.slots.flat()).size === 4, 'four distinct owner ids after split');

    const keeper = q.root.querySelector('td[data-cell-id="M00"]');
    check(keeper.getAttribute('colspan') == null && keeper.getAttribute('rowspan') == null,
      'keeper span attributes cleared to 1x1');
    const keeperTexts = cellParagraphs(q, 'M00');
    check(JSON.stringify(keeperTexts) === JSON.stringify([
      'Keeper line one',
      'Keeper line two',
      'Merged neighbour',
    ]), 'keeper retains all current paragraphs after split (including content moved in by the merge)');
    check(keeper.querySelector('strong') != null, 'keeper inline formatting retained');

    const fresh = q.root.querySelector(`td[data-cell-id="${newId}"]`);
    check(!!fresh, 'new cell TD exists in DOM');
    check(fresh.querySelectorAll('p').length === 1 && fresh.querySelector('p').textContent === '',
      'new cell contains one empty paragraph');
    check(q.root.querySelectorAll('td').length === 4, 'four TDs after split');

    check(t.splitCell(el, 0, 0) === false, 'splitting the now-1x1 keeper returns false');

    // Splitting addressed through a covered (non-anchor) coordinate also works.
    const q2 = makeEditor();
    const t2 = tableModule(q2);
    setDelta(q2, (d) => {
      paragraph(d, descriptor('SP2', 'V00', 0, 0), [{ text: 'A' }]);
      paragraph(d, descriptor('SP2', 'V01', 0, 1), [{ text: 'B' }]);
      paragraph(d, descriptor('SP2', 'V10', 1, 0), [{ text: 'C' }]);
      paragraph(d, descriptor('SP2', 'V11', 1, 1), [{ text: 'D' }]);
    });
    const el2 = tableElement(q2);
    check(t2.mergeCells(el2, { top: 0, left: 0, bottom: 2, right: 1 }) === true, 'vertical merge for split-by-covered-coordinate');
    check(t2.splitCell(el2, 1, 0) === true, 'split at covered coordinate (1,0) resolves to owner');
    const g2 = gridOf(q2, el2);
    check(g2.valid && g2.slots[0][0] === 'V00' && g2.slots[1][0] !== 'V00', 'vertical split restores two owners in column');
  }

  // ------------------------------------------------------------------
  // 7. Multi-paragraph cells survive optimize/update/balance and typing.
  // ------------------------------------------------------------------
  {
    const q = makeEditor();
    const t = tableModule(q);
    setDelta(q, (d) => {
      const multiDesc = descriptor('MO', 'MULTI', 0, 0);
      paragraph(d, multiDesc, [{ text: 'para one' }]);
      paragraph(d, multiDesc, [{ text: 'para two', attrs: { italic: true } }]);
      paragraph(d, multiDesc, []);
      paragraph(d, multiDesc, [{ text: 'para three' }]);
      paragraph(d, descriptor('MO', 'OTHER', 0, 1), [{ text: 'other' }]);
    });

    const td = q.root.querySelector('td[data-cell-id="MULTI"]');
    check(td.querySelectorAll('p').length === 4, 'four paragraphs live in one TD');
    check(q.root.querySelectorAll('td').length === 2, 'only two cells (not one TD per paragraph)');

    t.balanceTables();
    check(q.root.querySelectorAll('td').length === 2, 'balanceTables does not add filler TDs');
    q.update(Quill.sources.USER);
    await sleep(30);
    check(q.root.querySelectorAll('td').length === 2, 'after update/observer settle still two cells');
    check(q.root.querySelector('td[data-cell-id="MULTI"]').querySelectorAll('p').length === 4,
      'optimize does not split multi-paragraph cell into different cells');
    check(q.root.querySelector('td[data-cell-id="MULTI"] em') != null || q.root.querySelector('td[data-cell-id="MULTI"] i') != null,
      'italic formatting survives optimize');

    // Editing inside the multi-paragraph cell keeps the structure.
    const multiTd = q.root.querySelector('td[data-cell-id="MULTI"]');
    const lastP = multiTd.querySelectorAll('p')[3];
    const insertAt = Quill.find(lastP).offset(q.scroll) + lastP.textContent.length;
    q.insertText(insertAt, '!', Quill.sources.USER);
    await sleep(20);
    const multiTexts = cellParagraphs(q, 'MULTI');
    check(multiTexts.length === 4, 'paragraph count stable after edit');
    check(multiTexts[3].includes('para three!'), `typed edit lands in the cell's last paragraph (got ${JSON.stringify(multiTexts[3])})`);
    check(gridOf(q).valid, 'grid still valid after editing');
  }

  // ------------------------------------------------------------------
  // 8. Legacy table:rowId string format is read and converted to 1x1
  //    cells with occurrence-numbered rows and stable new ids.
  // ------------------------------------------------------------------
  {
    const q = makeEditor();
    const t = tableModule(q);
    const legacy = new Delta();
    legacy.insert('\n\n\n', { table: 'row-LEGACY-AAA' });
    legacy.insert('\n\n\n', { table: 'row-LEGACY-BBB' });
    q.setContents(legacy);

    check(q.root.querySelectorAll('table').length === 1, 'legacy table still renders');
    check(q.root.querySelectorAll('tr').length === 2, 'legacy two rows kept');
    check(q.root.querySelectorAll('td').length === 6, 'legacy six cells become six 1x1 cells');
    const g = gridOf(q);
    check(g.valid && g.rows === 2 && g.cols === 3, 'legacy grid converted to 2x3');
    check(g.slots.flat().every((id) => typeof id === 'string' && id.length > 0), 'every legacy position gets a cellId');
    check(new Set(g.slots.flat()).size === 6, 'six distinct converted cellIds');
    const tableIds = new Set(g.anchors.map((a) => a.tableId));
    check(tableIds.size === 1, 'all converted legacy cells share one tableId');
    const [onlyTableId] = tableIds;
    check(g.anchors.filter((a) => a.row === 0).length === 3 && g.anchors.filter((a) => a.row === 1).length === 3,
      'old rows numbered by occurrence');
    check(g.anchors.every((a) => a.rowspan === 1 && a.colspan === 1), 'every old cell is 1x1');
    check(g.anchors.map((a) => a.cellId).every((id) => id.includes('r0c') || id.includes('r1c')),
      'converted ids encode occurrence coordinates');

    // Legacy with real text and mixed inline formats.
    const q2 = makeEditor();
    setDelta(q2, (d) => {
      d.insert('hello', { bold: true });
      d.insert('\n', { table: 'row-OLD0' });
      d.insert('world');
      d.insert('\n', { table: 'row-OLD0' });
      d.insert('second-row');
      d.insert('\n', { table: 'row-OLD1' });
    });
    const g2 = gridOf(q2);
    check(g2.rows === 2 && g2.cols === 2, 'legacy text table converts rows/cells');
    check(q2.root.querySelector('td[data-cell-id^="tbl-"] strong') != null, 'legacy inline bold preserved');
    check(q2.getText().includes('hello') && q2.getText().includes('world') && q2.getText().includes('second-row'),
      'legacy cell text preserved');
    const legacyAttrs = descriptorAttrs(q2);
    check(legacyAttrs.length === 3 && legacyAttrs.every((a) => a.cellId && a.tableId),
      'legacy reopen emits new object descriptors');
  }

  // ------------------------------------------------------------------
  // 9. Delta JSON round-trip into a second editor rebuilds the same grid,
  //    content and identifiers.
  // ------------------------------------------------------------------
  {
    const q1 = makeEditor();
    const t1 = tableModule(q1);
    setDelta(q1, (d) => {
      const rich = descriptor('RT', 'R00', 0, 0);
      paragraph(d, rich, [{ text: 'Round trip' }]);
      paragraph(d, rich, [{ text: 'Bold', attrs: { bold: true } }]);
      paragraph(d, rich, [{ text: 'Link', attrs: { link: 'https://roundtrip.example/' } }]);
      paragraph(d, rich, [{ image: PNG_1PX }]);
      paragraph(d, descriptor('RT', 'R01', 0, 1), [{ text: 'One' }]);
      paragraph(d, descriptor('RT', 'R02', 0, 2), [{ text: 'Two' }]);
      paragraph(d, descriptor('RT', 'R10', 1, 0), [{ text: 'Three' }]);
      paragraph(d, descriptor('RT', 'R11', 1, 1), [{ text: 'Four' }]);
      paragraph(d, descriptor('RT', 'R12', 1, 2), [{ text: 'Five' }]);
    });
    t1.mergeCells(tableElement(q1), { top: 0, left: 0, bottom: 1, right: 3 }); // whole top row -> R00 1x3
    t1.mergeCells(tableElement(q1), { top: 1, left: 0, bottom: 2, right: 2 }); // bottom-left 2 cells -> R10 1x2
    const before = gridSummary(q1);
    const json = JSON.parse(JSON.stringify(q1.getContents()));

    const q2 = makeEditor();
    q2.setContents(json);
    const after = gridSummary(q2);

    check(JSON.stringify(after) === JSON.stringify(before), 'JSON Delta reopen rebuilds identical grid and ids');
    check(q2.root.querySelectorAll('table').length === 1, 'reopened document has one table');
    check(q2.root.querySelectorAll('tr').length === before.rows, 'reopened row count matches');
    check(q2.root.querySelectorAll('td').length === before.anchors.length, 'reopened anchor TD count matches');
    check(q2.getText() === q1.getText(), 'reopened text content identical');
    check(q2.root.querySelector('td[data-cell-id="R00"] strong') != null, 'bold survives JSON reopen');
    check(q2.root.querySelector('td[data-cell-id="R00"] a[href*="roundtrip.example"]') != null, 'link survives JSON reopen');
    check(q2.root.querySelector('td[data-cell-id="R00"] img') != null, 'image embed survives JSON reopen');
    check(JSON.stringify(descriptorAttrs(q2)) === JSON.stringify(descriptorAttrs(q1)),
      'descriptor objects (tableId/cellId/coords/spans) survive JSON round trip');

    // A second JSON hop (re-save from the reopened editor) stays stable.
    const json2 = JSON.parse(JSON.stringify(q2.getContents()));
    const q3 = makeEditor();
    q3.setContents(json2);
    check(JSON.stringify(gridSummary(q3)) === JSON.stringify(before), 'second reopen keeps the same grid/ids');
  }

  // ------------------------------------------------------------------
  // 10. Undo / redo of merge and split restores content, ids and the
  //     original selection as a single ordinary history step each.
  // ------------------------------------------------------------------
  {
    const q = makeEditor();
    const t = tableModule(q);
    setDelta(q, (d) => {
      paragraph(d, descriptor('HU', 'U00', 0, 0), [{ text: 'Undo me' }]);
      paragraph(d, descriptor('HU', 'U01', 0, 1), [{ text: 'Merge me' }]);
      paragraph(d, descriptor('HU', 'U10', 1, 0), [{ text: 'Row two A' }]);
      paragraph(d, descriptor('HU', 'U11', 1, 1), [{ text: 'Row two B' }]);
    });
    q.history.clear();
    const preMerge = gridSummary(q);
    const caret = setCaretInCell(q, 'U00', 0, 0);
    const undoLen = q.history.stack.undo.length;

    check(t.mergeCells(tableElement(q), { top: 0, left: 0, bottom: 1, right: 2 }) === true, 'merge for undo');
    check(q.history.stack.undo.length === undoLen + 1, 'one undo step for merge');
    check(gridSummary(q).slots[0][0] === 'U00' && gridSummary(q).slots[0][1] === 'U00', 'merged state before undo');

    q.history.undo();
    const afterUndo = gridSummary(q);
    check(JSON.stringify(afterUndo) === JSON.stringify(preMerge), 'undo restores grid, spans and cell ids');
    check(JSON.stringify(cellParagraphs(q, 'U00')) === JSON.stringify(['Undo me']), 'undo restores U00 content');
    check(JSON.stringify(cellParagraphs(q, 'U01')) === JSON.stringify(['Merge me']), 'undo restores U01 content');
    const selAfterUndo = q.getSelection() ? q.getSelection().index : null;
    check(selAfterUndo === caret, `undo restores original selection index (got ${selAfterUndo}, want ${caret})`);

    q.history.redo();
    const afterRedo = gridSummary(q);
    check(JSON.stringify(afterRedo.slots) === JSON.stringify([['U00', 'U00'], ['U10', 'U11']]),
      'redo reapplies the merge grid');
    check(q.root.querySelector('td[data-cell-id="U00"]').getAttribute('colspan') === '2', 'redo restores span DOM');
    check(JSON.stringify(cellParagraphs(q, 'U00')) === JSON.stringify(['Undo me', 'Merge me']),
      'redo restores merged content');
  }

  {
    const q = makeEditor();
    const t = tableModule(q);
    setDelta(q, (d) => {
      paragraph(d, descriptor('HS', 'S00', 0, 0), [{ text: 'Keep' }]);
      paragraph(d, descriptor('HS', 'S01', 0, 1), [{ text: 'Away' }]);
      paragraph(d, descriptor('HS', 'S10', 1, 0), [{ text: 'X' }]);
      paragraph(d, descriptor('HS', 'S11', 1, 1), [{ text: 'Y' }]);
    });
    q.history.clear();
    t.mergeCells(tableElement(q), { top: 0, left: 0, bottom: 1, right: 2 });
    const merged = gridSummary(q);
    q.history.clear(); // isolate the split as its own step
    const caret = setCaretInCell(q, 'S00');
    check(t.splitCell(tableElement(q), 0, 0) === true, 'split for undo');
    const split = gridSummary(q);
    check(split.valid && split.slots.flat().length === 4 && new Set(split.slots.flat()).size === 4,
      'split produces four owners');

    q.history.undo();
    check(JSON.stringify(gridSummary(q)) === JSON.stringify(merged), 'undo split restores merged grid and ids');
    check(q.root.querySelector('td[data-cell-id="S00"]').getAttribute('colspan') === '2', 'undo split restores colspan');
    const sel = q.getSelection() ? q.getSelection().index : null;
    check(sel === caret, `undo split restores selection (got ${sel}, want ${caret})`);

    q.history.redo();
    const redone = gridSummary(q);
    check(redone.valid && new Set(redone.slots.flat()).size === 4, 'redo split restores four cells');
  }

  // ------------------------------------------------------------------
  // 11. Plain (no-span) tables keep working add/delete row/column;
  //     span tables explicitly refuse those operations without changes.
  // ------------------------------------------------------------------
  {
    const q = makeEditor();
    const t = tableModule(q);
    q.setSelection(0, 0, Quill.sources.API);
    check(t.insertTable(2, 3) === true, 'insertTable via extended module works');
    let g = gridOf(q);
    check(g.rows === 2 && g.cols === 3 && g.valid, 'inserted table is 2x3 enhanced grid');
    check(q.root.querySelectorAll('td').length === 6, 'six initial TDs');

    const firstCellId = q.root.querySelector('td[data-cell-id]').getAttribute('data-cell-id');
    setCaretInCell(q, firstCellId);
    t.insertRowBelow(); // stock wrapper delegates to insertRow(1); return value is not propagated
    g = gridOf(q);
    check(g.rows === 3 && g.cols === 3 && g.valid, 'insertRowBelow works on plain table -> 3x3 grid');
    check(q.root.querySelectorAll('td').length === 9, 'nine TDs after row insert');
    check(g.slots.flat().every((id) => typeof id === 'string' && id), 'new row positions owned');

    t.insertColumnRight();
    g = gridOf(q);
    check(g.rows === 3 && g.cols === 4 && g.valid, 'insertColumnRight works on plain table -> 3x4 grid');
    check(q.root.querySelectorAll('td').length === 12, 'twelve TDs after column insert');

    check(t.deleteRow() === true, 'deleteRow works on plain table');
    g = gridOf(q);
    check(g.rows === 2 && g.cols === 4 && g.valid, 'row deleted -> 2x4 grid');
    check(q.root.querySelectorAll('td').length === 8, 'eight TDs after row delete');

    check(t.deleteColumn() === true, 'deleteColumn works on plain table');
    g = gridOf(q);
    check(g.rows === 2 && g.cols === 3 && g.valid, 'column deleted -> 2x3 grid');
    check(q.root.querySelectorAll('td').length === 6, 'six TDs after column delete');
  }

  {
    const q = makeEditor();
    const t = tableModule(q);
    setDelta(q, (d) => {
      paragraph(d, descriptor('RS', 'R00', 0, 0, 2, 2), [{ text: 'Big merged' }]);
      paragraph(d, descriptor('RS', 'R02', 0, 2), [{ text: 'Top right' }]);
      paragraph(d, descriptor('RS', 'R12', 1, 2), [{ text: 'Middle right' }]);
      paragraph(d, descriptor('RS', 'R20', 2, 0), [{ text: 'Bottom left' }]);
      paragraph(d, descriptor('RS', 'R21', 2, 1), [{ text: 'Bottom mid' }]);
      paragraph(d, descriptor('RS', 'R22', 2, 2), [{ text: 'Bottom right' }]);
    });
    const before = snapshot(q);
    q.setSelection(0, 0, Quill.sources.API);
    // The *Below/Right wrappers do not propagate return values; the direct
    // offset methods do and must refuse span tables with false.
    check(t.insertRow(0) === false, 'row insert above refused on span table');
    check(t.insertRow(1) === false, 'row insert below refused on span table');
    check(t.insertColumn(0) === false, 'column insert left refused on span table');
    check(t.insertColumn(1) === false, 'column insert right refused on span table');
    check(t.deleteRow() === false, 'row delete refused on span table');
    check(t.deleteColumn() === false, 'column delete refused on span table');
    t.insertRowBelow();
    t.insertColumnRight();
    check(snapshot(q) === before, 'span-table row/col refusals change no state');
    check(q.root.querySelectorAll('td').length === gridSummary(q).anchors.length, 'DOM still matches anchor count');
  }

  // ------------------------------------------------------------------
  // 12. Different tables in one document get distinct tableIds and the
  //     extension leaves an unregistered-style document usable.
  // ------------------------------------------------------------------
  {
    const q = makeEditor();
    const t = tableModule(q);
    setDelta(q, (d) => {
      paragraph(d, descriptor('DOC-A', 'DA00', 0, 0), [{ text: 'A1' }]);
      paragraph(d, descriptor('DOC-A', 'DA01', 0, 1), [{ text: 'A2' }]);
      d.insert('\n');
      paragraph(d, descriptor('DOC-B', 'DB00', 0, 0), [{ text: 'B1' }]);
      paragraph(d, descriptor('DOC-B', 'DB01', 0, 1), [{ text: 'B2' }]);
    });
    const tables = q.root.querySelectorAll('table');
    check(tables.length === 2, 'two separate tables in one document');
    const ga = t.getGrid(tables[0]);
    const gb = t.getGrid(tables[1]);
    check(ga.anchors.every((a) => a.tableId === 'DOC-A'), 'first table tableId DOC-A');
    check(gb.anchors.every((a) => a.tableId === 'DOC-B'), 'second table tableId DOC-B');
    check(ga.slots.flat().join(',') !== gb.slots.flat().join(','), 'cellIds unique across tables');
    const merged = t.mergeCells(tables[0], { top: 0, left: 0, bottom: 1, right: 2 });
    check(merged === true, 'merge only affects the targeted table');
    check(q.root.querySelectorAll('table')[1].querySelectorAll('td').length === 2, 'second table untouched');
  }
}

export default { run };
