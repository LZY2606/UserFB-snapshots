/**
 * Feature cases for the optional merged-table extension.
 *
 * Loaded by task_support/feature.html (and by the local Node/jsdom runner
 * used during development). `run(check, api)` must call `check(condition,
 * message)` for every assertion; `api` provides `Quill` and `createEditor`.
 */

const T = 'mt';

function descriptor(tableId, cellId, row, col, rowspan = 1, colspan = 1) {
  return { tableId, cellId, row, col, rowspan, colspan };
}

function makeDelta(Quill, table) {
  const Delta = Quill.import('delta');
  const delta = new Delta();
  for (const cell of table.cells) {
    const d = cell.desc;
    const paragraphs = cell.paragraphs.length ? cell.paragraphs : [{ text: '' }];
    for (const para of paragraphs) {
      if (para.embed) {
        delta.insert({ [para.embed.key]: para.embed.value });
        if (para.attributes) delta.ops[delta.ops.length - 1].attributes = para.attributes;
      } else if (para.text) {
        delta.insert(para.text, para.attributes || {});
      }
      delta.insert('\n', { table: d });
    }
  }
  return delta;
}

/** Build an editor with a new-format table. `cells` use the helpers below. */
async function loadTable(api, cells, { mount = true } = {}) {
  const { Quill, createEditor } = api;
  const host = document.createElement('div');
  host.className = 'case-editor-host';
  host.style.width = '760px';
  if (mount) document.body.appendChild(host);
  const q = createEditor(host);
  const delta = makeDelta(Quill, { cells });
  q.setContents(delta);
  await tick();
  const tableEl = q.root.querySelector('table');
  return { q, host, tableEl, delta };
}

function cell(desc, paragraphs) {
  return { desc, paragraphs: paragraphs || [{ text: '' }] };
}

function p(text, attributes) {
  return { text, attributes };
}

function embed(key, value, attributes) {
  return { embed: { key, value }, attributes };
}

const tick = (ms = 25) => new Promise((resolve) => setTimeout(resolve, ms));

/** Place the caret inside the first paragraph of the TD with the given cellId. */
function selectCellById(api, q, cellId) {
  const { Quill } = api;
  const td = q.root.querySelector(`td[data-cell-id="${cellId}"]`);
  if (!td) throw new Error(`cell ${cellId} not found in DOM`);
  const p = td.querySelector('p');
  const blot = Quill.find(p || td);
  const index = blot.offset(q.scroll) + (p ? 1 : 0);
  q.setSelection(index, 0, Quill.sources.SILENT);
}

function gridAt(grid, r, c) {
  return grid.slots[r][c];
}

function assertGridOwnership(check, grid, rows, cols, expected) {
  check(grid.rows === rows, `grid.rows ${grid.rows} !== ${rows}`);
  check(grid.cols === cols, `grid.cols ${grid.cols} !== ${cols}`);
  check(Array.isArray(grid.slots) && grid.slots.length === rows, 'slots has one row per logical row');
  for (let r = 0; r < rows; r += 1) {
    check(Array.isArray(grid.slots[r]) && grid.slots[r].length === cols, `slots[${r}] has ${cols} cols`);
    for (let c = 0; c < cols; c += 1) {
      const owner = gridAt(grid, r, c);
      check(typeof owner === 'string' && owner.length > 0, `slot (${r},${c}) has an owner cellId`);
      if (expected) {
        const wanted = expected(r, c);
        if (wanted != null) {
          check(owner === wanted, `slot (${r},${c}) owner ${owner} !== ${wanted}`);
        }
      }
    }
  }
  const ids = grid.anchors.map((a) => a.cellId);
  check(new Set(ids).size === ids.length, 'cellIds are unique within the table');
  check(grid.anchors.every((a) => a.tableId && a.cellId), 'tableId/cellId are non-empty strings');
}

function tableJson(q) {
  return JSON.stringify(q.getContents());
}

async function run(check, api) {
  const { Quill, createEditor } = api;
  const cases = [];
  const test = (name, fn) => cases.push({ name, fn });

  // ---------------------------------------------------------------------------
  // 1. Horizontal merge of two complete cells
  // ---------------------------------------------------------------------------
  test('horizontal merge keeps top-left id and joins content', async () => {
    const T1 = 'tbl-h';
    const { q } = await loadTable(api, [
      cell(descriptor(T1, 'h00', 0, 0), [p('左上A', { bold: true }), p('左上A2')]),
      cell(descriptor(T1, 'h01', 0, 1), [p('右上B', { link: 'https://example.com' })]),
      cell(descriptor(T1, 'h02', 0, 2), [p('第三格C')]),
      cell(descriptor(T1, 'h10', 1, 0), [p('下左D')]),
      cell(descriptor(T1, 'h11', 1, 1), [p('下中E')]),
      cell(descriptor(T1, 'h12', 1, 2), [p('下右F')]),
    ]);
    const t = q.getModule('table');
    const tableEl = q.root.querySelector('table');
    q.setSelection(0, 0, Quill.sources.SILENT);

    const before = t.getGrid(tableEl);
    check(before.valid === true, 'initial grid valid');
    check(before.anchors.length === 6, 'six anchors before merge');

    const ok = t.mergeCells(tableEl, { top: 0, left: 0, bottom: 1, right: 2 });
    check(ok === true, 'horizontal merge returns true');
    await tick();

    const grid = t.getGrid(q.root.querySelector('table'));
    assertGridOwnership(check, grid, 2, 3, (r, c) => {
      if (r === 0 && c <= 1) return 'h00';
      if (r === 0 && c === 2) return 'h02';
      return `h1${c}`;
    });
    const mergedAnchor = grid.anchors.find((a) => a.cellId === 'h00');
    check(mergedAnchor.rowspan === 1 && mergedAnchor.colspan === 2, 'merged anchor spans 1x2');
    check(mergedAnchor.row === 0 && mergedAnchor.col === 0, 'merged anchor stays at top-left');

    const td = q.root.querySelector('td[data-cell-id="h00"]');
    check(!!td, 'kept top-left TD exists with h00');
    check(td.getAttribute('colspan') === '2', 'DOM TD has colspan=2');
    check(td.querySelectorAll('p').length === 3, 'merged cell contains three paragraphs (2 + 1 moved)');
    check(q.root.querySelector('td[data-cell-id="h01"]') == null, 'source h01 TD removed');

    const delta = q.getContents();
    const tableOps = delta.ops.filter((o) => o.attributes && o.attributes.table);
    // Merged cell has 3 paragraphs; the four untouched cells each have one.
    check(tableOps.length === 7, `every paragraph repeats a table descriptor (got ${tableOps.length}, want 7)`);
    check(
      !tableOps.some((o) => o.attributes.table.cellId === 'h01'),
      'absorbed h01 identity is no longer serialized',
    );
    const mergedDescs = tableOps
      .map((o) => o.attributes.table)
      .filter((d) => d.cellId === 'h00');
    check(mergedDescs.length === 3, 'three paragraphs carry h00 descriptor');
    check(
      mergedDescs.every((d) => d.colspan === 2 && d.rowspan === 1 && d.tableId === T1),
      'all merged paragraphs repeat identical 1x2 descriptor',
    );
    // Rich content survived as structured ops, not flattened strings.
    const json = JSON.stringify(delta);
    check(json.includes('左上A'), 'bold cell text present');
    check(json.includes('右上B'), 'moved cell text present');
    check(delta.ops.some((o) => o.attributes && o.attributes.bold === true), 'bold op preserved');
    check(
      delta.ops.some((o) => o.attributes && o.attributes.link === 'https://example.com'),
      'link attribute preserved through merge',
    );
    check(q.root.querySelector('strong') != null, 'bold rendered as <strong>');
    check(q.root.querySelector('a[href="https://example.com"]') != null, 'link rendered as <a>');
  });

  // ---------------------------------------------------------------------------
  // 2. Vertical merge and preserved covered rows
  // ---------------------------------------------------------------------------
  test('vertical merge keeps covered TR in DOM and grid', async () => {
    const T1 = 'tbl-v';
    const { q } = await loadTable(api, [
      cell(descriptor(T1, 'v00', 0, 0), [p('V00')]),
      cell(descriptor(T1, 'v01', 0, 1), [p('V01')]),
      cell(descriptor(T1, 'v10', 1, 0), [p('V10')]),
      cell(descriptor(T1, 'v11', 1, 1), [p('V11')]),
      cell(descriptor(T1, 'v20', 2, 0), [p('V20')]),
      cell(descriptor(T1, 'v21', 2, 1), [p('V21')]),
    ]);
    const t = q.getModule('table');
    const ok = t.mergeCells(q.root.querySelector('table'), { top: 0, left: 0, bottom: 2, right: 1 });
    check(ok === true, 'vertical merge returns true');
    await tick();

    const grid = t.getGrid(q.root.querySelector('table'));
    assertGridOwnership(check, grid, 3, 2, (r, c) => {
      if (c === 0 && r <= 1) return 'v00';
      if (c === 0 && r === 2) return 'v20';
      return `v${r}1`;
    });
    const anchor = grid.anchors.find((a) => a.cellId === 'v00');
    check(anchor.rowspan === 2 && anchor.colspan === 1, 'v00 is 2x1');
    check(q.root.querySelectorAll('tr').length === 3, 'all three logical rows remain as TR elements');
    const td = q.root.querySelector('td[data-cell-id="v00"]');
    check(td.getAttribute('rowspan') === '2', 'DOM TD has rowspan=2');
    check(td.textContent.includes('V00') && td.textContent.includes('V10'), 'both paragraphs moved into v00');
  });

  // ---------------------------------------------------------------------------
  // 3. Whole-table merge: every covered row survives
  // ---------------------------------------------------------------------------
  test('whole-table merge preserves all covered rows and one owner', async () => {
    const T1 = 'tbl-all';
    const cells = [];
    for (let r = 0; r < 3; r += 1) {
      for (let c = 0; c < 3; c += 1) {
        cells.push(cell(descriptor(T1, `a${r}${c}`, r, c), [p(`cell-${r}-${c}`)]));
      }
    }
    const { q } = await loadTable(api, cells);
    const t = q.getModule('table');
    const ok = t.mergeCells(q.root.querySelector('table'), { top: 0, left: 0, bottom: 3, right: 3 });
    check(ok === true, 'whole table merge true');
    await tick();

    const grid = t.getGrid(q.root.querySelector('table'));
    assertGridOwnership(check, grid, 3, 3, () => 'a00');
    check(grid.anchors.length === 1, 'only one anchor after whole-table merge');
    check(grid.anchors[0].rowspan === 3 && grid.anchors[0].colspan === 3, 'anchor spans 3x3');
    check(q.root.querySelectorAll('tr').length === 3, 'three TRs preserved');
    check(q.root.querySelectorAll('td').length === 1, 'exactly one TD in DOM');
    const td = q.root.querySelector('td[data-cell-id="a00"]');
    check(td.getAttribute('rowspan') === '3' && td.getAttribute('colspan') === '3', '3x3 attrs');
    check(td.querySelectorAll('p').length === 9, 'all nine cell paragraphs moved (empty none here)');
    for (let r = 0; r < 3; r += 1) {
      for (let c = 0; c < 3; c += 1) {
        check(td.textContent.includes(`cell-${r}-${c}`), `content cell-${r}-${c} moved`);
      }
    }
  });

  // ---------------------------------------------------------------------------
  // 4. Merge with empty paragraphs preserved
  // ---------------------------------------------------------------------------
  test('empty paragraphs inside merged cells are retained', async () => {
    const T1 = 'tbl-empty';
    const { q } = await loadTable(api, [
      cell(descriptor(T1, 'e0', 0, 0), [p('first'), { text: '' }, p('third')]),
      cell(descriptor(T1, 'e1', 0, 1), [{ text: '' }]),
    ]);
    const t = q.getModule('table');
    const ok = t.mergeCells(q.root.querySelector('table'), { top: 0, left: 0, bottom: 1, right: 2 });
    check(ok === true, 'merge with empties true');
    await tick();
    const td = q.root.querySelector('td[data-cell-id="e0"]');
    check(td.querySelectorAll('p').length === 4, '3 paragraphs from e0 (incl. empty) + 1 empty from e1');
    const grid = t.getGrid(q.root.querySelector('table'));
    const descs = q.getContents().ops.filter((o) => o.attributes?.table?.cellId === 'e0');
    check(descs.length === 4, 'four newline descriptors for the merged cell');
  });

  // ---------------------------------------------------------------------------
  // 5. Legal merge involving an existing span; cut-through rejection
  // ---------------------------------------------------------------------------
  test('legal merge over existing span works; rect cutting span is rejected', async () => {
    const T1 = 'tbl-span';
    // A is a 2x2 span at (0,0); B at (0,2); F fills (1,2); row 2 has C/D/E.
    const { q } = await loadTable(api, [
      cell(descriptor(T1, 'A', 0, 0, 2, 2), [p('SPAN-A')]),
      cell(descriptor(T1, 'B', 0, 2), [p('B')]),
      cell(descriptor(T1, 'F', 1, 2), [p('F')]),
      cell(descriptor(T1, 'C', 2, 0), [p('C')]),
      cell(descriptor(T1, 'D', 2, 1), [p('D')]),
      cell(descriptor(T1, 'E', 2, 2), [p('E')]),
    ]);
    const t = q.getModule('table');
    let grid = t.getGrid(q.root.querySelector('table'));
    check(grid.valid === true && grid.rows === 3 && grid.cols === 3, 'spanned grid is 3x3');
    check(gridAt(grid, 1, 1) === 'A', 'span owner covers (1,1)');
    check(gridAt(grid, 1, 2) === 'F', 'cell F owns (1,2)');

    // Legal: contain A (2x2) together with B (0,2) and F (1,2):
    // rect rows [0,2), cols [0,3).
    const legal = t.mergeCells(q.root.querySelector('table'), { top: 0, left: 0, bottom: 2, right: 3 });
    check(legal === true, 'merge containing an existing span + complete cells is legal');
    await tick();
    grid = t.getGrid(q.root.querySelector('table'));
    check(grid.valid === true, 'grid valid after span-containing merge');
    check(gridAt(grid, 0, 0) === 'A' && gridAt(grid, 1, 2) === 'A', 'A now spans 2x3');
    const a = grid.anchors.find((x) => x.cellId === 'A');
    check(a.rowspan === 2 && a.colspan === 3, 'A geometry updated to 2x3');
    check(q.root.querySelectorAll('tr').length === 3, 'rows preserved');

    // Rebuild a fresh spanned table for rejection checks.
    const env2 = await loadTable(api, [
      cell(descriptor(T1, 'A2', 0, 0, 2, 2), [p('SPAN-A2')]),
      cell(descriptor(T1, 'B2', 0, 2), [p('B2')]),
      cell(descriptor(T1, 'F2', 1, 2), [p('F2')]),
      cell(descriptor(T1, 'C2', 2, 0), [p('C2')]),
      cell(descriptor(T1, 'D2', 2, 1), [p('D2')]),
      cell(descriptor(T1, 'E2', 2, 2), [p('E2')]),
    ]);
    const q2 = env2.q;
    const t2 = q2.getModule('table');
    const table2 = q2.root.querySelector('table');
    const beforeJson = tableJson(q2);
    const history = q2.getModule('history');
    const undoBefore = history.stack.undo.length;
    q2.setSelection(4, 0, Quill.sources.API);
    const selBefore = q2.getSelection();

    // Rect cuts through A2's rowspan (bottom=1 slices the 2-row span).
    const cut = t2.mergeCells(table2, { top: 0, left: 0, bottom: 1, right: 3 });
    check(cut === false, 'cutting through a rowspan is rejected');
    check(tableJson(q2) === beforeJson, 'Delta unchanged after rejected merge');
    check(history.stack.undo.length === undoBefore, 'history unchanged after rejection');
    const gridAfterCut = t2.getGrid(q2.root.querySelector('table'));
    check(gridAfterCut.anchors.some((a) => a.cellId === 'A2' && a.rowspan === 2), 'span intact after rejection');
    const selAfter = q2.getSelection();
    if (selBefore && selAfter) {
      check(selAfter.index === selBefore.index, 'selection unchanged after rejection');
    }

    // Out of bounds / non-integer / single cell.
    check(t2.mergeCells(table2, { top: 0, left: 0, bottom: 4, right: 1 }) === false, 'out-of-range bottom rejected');
    check(t2.mergeCells(table2, { top: 0, left: 0, bottom: 2, right: 4 }) === false, 'out-of-range right rejected');
    check(t2.mergeCells(table2, { top: 0.5, left: 0, bottom: 2, right: 1 }) === false, 'non-integer top rejected');
    check(t2.mergeCells(table2, { top: 0, left: 0, bottom: 2, right: 1.5 }) === false, 'non-integer right rejected');
    check(t2.mergeCells(table2, { top: 1, left: 0, bottom: 2, right: 1 }) === false, 'single 1x1 cell merge rejected');
    check(t2.mergeCells(null, { top: 0, left: 0, bottom: 1, right: 2 }) === false, 'missing table rejected');
    check(tableJson(q2) === beforeJson, 'Delta still unchanged after all rejected calls');
  });

  // ---------------------------------------------------------------------------
  // 6. Split behavior
  // ---------------------------------------------------------------------------
  test('split restores 1x1 cells with new ids for covered positions', async () => {
    const T1 = 'tbl-split';
    const { q } = await loadTable(api, [
      cell(descriptor(T1, 's00', 0, 0, 2, 2), [p('KEEP-1'), p('KEEP-2')]),
      cell(descriptor(T1, 's02', 0, 2), [p('S02')]),
      cell(descriptor(T1, 's12', 1, 2), [p('S12')]),
      cell(descriptor(T1, 's20', 2, 0), [p('S20')]),
      cell(descriptor(T1, 's21', 2, 1), [p('S21')]),
      cell(descriptor(T1, 's22', 2, 2), [p('S22')]),
    ]);
    const t = q.getModule('table');
    // s00 is loaded directly as an existing 2x2 merged cell.
    const splitAtCovered = t.splitCell(q.root.querySelector('table'), 1, 1);
    check(splitAtCovered === true, 'split at covered position returns true');
    await tick();

    const grid = t.getGrid(q.root.querySelector('table'));
    assertGridOwnership(check, grid, 3, 3, (r, c) => {
      if (r === 0 && c === 0) return 's00'; // top-left keeps id
      if (r === 0 && c === 2) return 's02';
      if (r === 1 && c === 2) return 's12';
      if (r === 2 && c === 0) return 's20';
      if (r === 2 && c === 1) return 's21';
      if (r === 2 && c === 2) return 's22';
      return null; // new ids for (0,1),(1,0),(1,1)
    });
    const kept = grid.anchors.find((a) => a.cellId === 's00');
    check(kept.rowspan === 1 && kept.colspan === 1 && kept.row === 0 && kept.col === 0, 'kept cell is 1x1 at origin');
    const keptTd = q.root.querySelector('td[data-cell-id="s00"]');
    check(keptTd.querySelectorAll('p').length === 2, 'kept cell retains both paragraphs');
    check(keptTd.textContent.includes('KEEP-1') && keptTd.textContent.includes('KEEP-2'), 'kept content intact');
    const keptIds = new Set(['s00', 's02', 's12', 's20', 's21', 's22']);
    const newOnes = grid.anchors.filter((a) => !keptIds.has(a.cellId));
    check(newOnes.length === 3, 'three new cells created for the other covered positions');
    check(newOnes.every((a) => a.rowspan === 1 && a.colspan === 1), 'new cells are 1x1');
    check(new Set(newOnes.map((a) => a.cellId)).size === 3, 'new cell ids unique');
    for (const a of newOnes) {
      const td = q.root.querySelector(`td[data-cell-id="${a.cellId}"]`);
      check(!!td && td.querySelectorAll('p').length === 1, `new cell ${a.cellId} has one empty paragraph`);
    }
    check(t.splitCell(q.root.querySelector('table'), 0, 0) === false, 'splitting a 1x1 cell returns false');
    check(t.splitCell(q.root.querySelector('table'), 9, 9) === false, 'split out of bounds returns false');
    check(t.splitCell(q.root.querySelector('table'), 'x', 0) === false, 'split non-integer returns false');
  });

  test('split of whole-table merge creates eight empty cells', async () => {
    const T1 = 'tbl-split-all';
    const cells = [];
    for (let r = 0; r < 2; r += 1) {
      for (let c = 0; c < 2; c += 1) {
        cells.push(cell(descriptor(T1, `w${r}${c}`, r, c), [p(`w${r}${c}`)]));
      }
    }
    const { q } = await loadTable(api, cells);
    const t = q.getModule('table');
    check(t.mergeCells(q.root.querySelector('table'), { top: 0, left: 0, bottom: 2, right: 2 }) === true, 'merge 2x2 whole');
    await tick();
    check(t.splitCell(q.root.querySelector('table'), 1, 1) === true, 'split whole merge');
    await tick();
    const grid = t.getGrid(q.root.querySelector('table'));
    check(grid.anchors.length === 4, 'back to four anchors');
    check(grid.anchors.every((a) => a.rowspan === 1 && a.colspan === 1), 'all 1x1 after split');
    check(grid.anchors.find((a) => a.cellId === 'w00') != null, 'original top-left id kept');
  });

  // ---------------------------------------------------------------------------
  // 7. Multi-paragraph optimization / typing inside a merged cell
  // ---------------------------------------------------------------------------
  test('adding a paragraph inside a merged cell stays one cell', async () => {
    const T1 = 'tbl-type';
    const { q } = await loadTable(api, [
      cell(descriptor(T1, 'm0', 0, 0, 1, 2), [p('行内', { bold: true })]),
      cell(descriptor(T1, 'm1', 1, 0), [p('下')]),
      cell(descriptor(T1, 'm2', 1, 1), [p('右')]),
    ]);
    const t = q.getModule('table');
    await tick();
    // Move caret to the end of the merged cell's paragraph text.
    const td = q.root.querySelector('td[data-cell-id="m0"]');
    const firstP = td.querySelector('p');
    const blot = Quill.find(firstP);
    const startIndex = blot.offset(q.scroll) + blot.length() - 1; // before implicit newline
    q.setSelection(startIndex, 0, Quill.sources.SILENT);
    // Press Enter equivalent: insert a newline then text through the editor API.
    q.insertText(startIndex, '\n', Quill.sources.USER);
    await tick();
    q.insertText(startIndex + 1, '新增段落', Quill.sources.USER);
    await tick();
    q.scroll.optimize();
    await tick();

    const grid = t.getGrid(q.root.querySelector('table'));
    check(grid.valid === true, 'grid still valid after typing');
    const m0 = grid.anchors.find((a) => a.cellId === 'm0');
    check(!!m0 && m0.colspan === 2, 'm0 remains the merged 1x2 cell');
    check(q.root.querySelectorAll('td[data-cell-id="m0"]').length === 1, 'still exactly one TD for m0');
    const m0Td = q.root.querySelector('td[data-cell-id="m0"]');
    check(m0Td.querySelectorAll('p').length >= 2, 'merged TD now has multiple paragraphs');
    const descs = q.getContents().ops.filter((o) => o.attributes?.table?.cellId === 'm0');
    check(descs.length >= 2, 'new paragraph repeats m0 descriptor in Delta');
    check(descs.every((o) => o.attributes.table.colspan === 2), 'new paragraph keeps span descriptor');
    check(q.root.textContent.includes('新增段落'), 'typed text present');
    // Inline format survives on the original run.
    check(q.root.querySelector('td[data-cell-id="m0"] strong') != null, 'bold formatting retained');
  });

  // ---------------------------------------------------------------------------
  // 8. Legacy table:rowId string format reading
  // ---------------------------------------------------------------------------
  test('legacy string table format is converted to numbered 1x1 cells', async () => {
    const { Quill, createEditor } = api;
    const host = document.createElement('div');
    document.body.appendChild(host);
    const q = createEditor(host);

    // Craft a legacy Delta: two rows, three cells each; row strings shared
    // per row exactly like the stock table format.
    const Delta = Quill.import('delta');
    const legacy = new Delta();
    const rowA = 'row-aaaa1111';
    const rowB = 'row-bbbb2222';
    const legacyCells = [
      ['A1', rowA], ['A2', rowA], ['A3', rowA],
      ['B1', rowB], ['B2', rowB], ['B3', rowB],
    ];
    for (const [text, row] of legacyCells) {
      legacy.insert(text);
      legacy.insert('\n', { table: row });
    }
    q.setContents(legacy);
    await tick();

    const t = q.getModule('table');
    const grid = t.getGrid(q.root.querySelector('table'));
    check(grid.rows === 2 && grid.cols === 3, 'legacy table becomes 2x3 grid');
    check(grid.anchors.length === 6, 'six 1x1 cells converted');
    check(grid.anchors.every((a) => a.rowspan === 1 && a.colspan === 1), 'all legacy cells are 1x1');
    check(grid.anchors.every((a) => a.tableId && a.cellId), 'new stable ids assigned');
    const byPos = {};
    grid.anchors.forEach((a) => {
      byPos[`${a.row}-${a.col}`] = a.cellId;
    });
    check(grid.slots[0][0] === byPos['0-0'] && grid.slots[0][2] === byPos['0-2'], 'row 0 numbered by appearance');
    check(grid.slots[1][0] === byPos['1-0'] && grid.slots[1][2] === byPos['1-2'], 'row 1 numbered by appearance');
    const tableIds = new Set(grid.anchors.map((a) => a.tableId));
    check(tableIds.size === 1, 'one legacy table gets one tableId');

    const now = q.getContents();
    const tableAttrs = now.ops.map((o) => o.attributes && o.attributes.table).filter(Boolean);
    check(tableAttrs.every((v) => typeof v === 'object'), 'saved Delta now uses object descriptors');
    check(
      tableAttrs.every((d) => d.tableId && d.cellId && Number.isInteger(d.row) && Number.isInteger(d.col)),
      'descriptors carry non-empty ids and integer coords',
    );
    const texts = q.getText();
    ['A1', 'A2', 'A3', 'B1', 'B2', 'B3'].forEach((x) => check(texts.includes(x), `legacy text ${x} readable`));

    // The stock insertTable path (string format produced by the module) also
    // reads correctly once the extension is registered.
    const host2 = document.createElement('div');
    document.body.appendChild(host2);
    const q2 = createEditor(host2);
    q2.setSelection(0, 0, Quill.sources.SILENT);
    q2.getModule('table').insertTable(2, 3);
    await tick();
    const grid2 = q2.getModule('table').getGrid(q2.root.querySelector('table'));
    check(grid2.rows === 2 && grid2.cols === 3 && grid2.anchors.length === 6, 'stock insertTable converts');
    check(q2.getContents().ops.some((o) => o.attributes?.table && typeof o.attributes.table === 'object'), 'stock-created table persisted as objects');
  });

  // ---------------------------------------------------------------------------
  // 9. Delta JSON round trip into another editor
  // ---------------------------------------------------------------------------
  test('getContents JSON roundtrip rebuilds grid, ids and rich content', async () => {
    const T1 = 'tbl-round';
    const { q } = await loadTable(api, [
      cell(descriptor(T1, 'r00', 0, 0), [
        p('粗体', { bold: true }),
        p('链接', { link: 'https://example.org/x' }),
        embed('image', 'data:image/png;base64,AAAA', { alt: 'x' }),
      ]),
      cell(descriptor(T1, 'r01', 0, 1), [p('合并入格')]),
      cell(descriptor(T1, 'r10', 1, 0), [p('下行一')]),
      cell(descriptor(T1, 'r11', 1, 1), [p('下行二')]),
    ]);
    const t = q.getModule('table');
    check(t.mergeCells(q.root.querySelector('table'), { top: 0, left: 0, bottom: 1, right: 2 }) === true, 'roundtrip setup merge');
    await tick(60);
    const json = JSON.parse(JSON.stringify(q.getContents()));

    const host2 = document.createElement('div');
    document.body.appendChild(host2);
    const q2 = createEditor(host2);
    q2.setContents(JSON.parse(JSON.stringify(json)));
    await tick(60);

    const t2 = q2.getModule('table');
    const g1 = t.getGrid(q.root.querySelector('table'));
    const g2 = t2.getGrid(q2.root.querySelector('table'));
    check(g2.rows === g1.rows && g2.cols === g1.cols, 'roundtrip grid dimensions equal');
    check(
      JSON.stringify(g2.slots) === JSON.stringify(g1.slots),
      'roundtrip slot ownership/ids equal',
    );
    check(
      JSON.stringify(g2.anchors.map((a) => [a.tableId, a.cellId, a.row, a.col, a.rowspan, a.colspan])) ===
        JSON.stringify(g1.anchors.map((a) => [a.tableId, a.cellId, a.row, a.col, a.rowspan, a.colspan])),
      'roundtrip anchor identities and geometry equal',
    );
    const reopened = JSON.parse(JSON.stringify(q2.getContents()));
    check(JSON.stringify(reopened.ops) === JSON.stringify(json.ops), 'Delta ops survive JSON roundtrip');
    check(q2.root.querySelectorAll('table').length === 1, 'one table rebuilt');
    check(q2.root.querySelectorAll('tr').length === g1.rows, 'rows rebuilt');
    check(q2.root.querySelector('td[data-cell-id="r00"][colspan="2"]') != null, 'merged TD rebuilt with span and id');
    check(q2.root.querySelector('strong') != null, 'bold rebuilt');
    check(q2.root.querySelector('a[href="https://example.org/x"]') != null, 'link rebuilt');
    check(q2.root.querySelector('img') != null, 'inline embed (image) rebuilt');

    // Re-open once more from the reopened Delta to prove stability.
    const host3 = document.createElement('div');
    document.body.appendChild(host3);
    const q3 = createEditor(host3);
    q3.setContents(q2.getContents());
    await tick(60);
    const g3 = q3.getModule('table').getGrid(q3.root.querySelector('table'));
    check(JSON.stringify(g3.slots) === JSON.stringify(g1.slots), 'second reopen keeps same ids');
  });

  // ---------------------------------------------------------------------------
  // 10. Undo / redo as single steps restoring content, ids and selection
  // ---------------------------------------------------------------------------
  test('merge undo/redo restores content, cell ids and selection', async () => {
    const T1 = 'tbl-history';
    const { q } = await loadTable(api, [
      cell(descriptor(T1, 'u00', 0, 0), [p('零点')]),
      cell(descriptor(T1, 'u01', 0, 1), [p('一点')]),
      cell(descriptor(T1, 'u02', 0, 2), [p('二点')]),
      cell(descriptor(T1, 'u10', 1, 0), [p('三一')]),
      cell(descriptor(T1, 'u11', 1, 1), [p('三二')]),
      cell(descriptor(T1, 'u12', 1, 2), [p('三三')]),
    ]);
    const t = q.getModule('table');
    const history = q.getModule('history');
    history.clear();
    await tick();

    // Place the caret inside the first cell and remember the Quill index.
    const firstTd = q.root.querySelector('td[data-cell-id="u00"] p');
    const firstPBlot = Quill.find(firstTd);
    const caretIndex = firstPBlot.offset(q.scroll) + 1; // inside the text
    q.setSelection(caretIndex, 0, Quill.sources.USER);
    await tick();
    const selBefore = q.getSelection();
    check(!!selBefore && selBefore.index === caretIndex, 'test selection established');

    const beforeGrid = t.getGrid(q.root.querySelector('table'));
    const beforeText = q.getText();
    const undoStackBefore = history.stack.undo.length;

    const ok = t.mergeCells(q.root.querySelector('table'), { top: 0, left: 0, bottom: 1, right: 2 });
    check(ok === true, 'merge for history test true');
    check(history.stack.undo.length === undoStackBefore + 1, 'merge is exactly one undo step');
    await tick(40);
    check(history.stack.undo.length === undoStackBefore + 1, 'no extra history step from async reconcile');
    check(t.getGrid(q.root.querySelector('table')).slots[0][1] === 'u00', 'merged state present');

    history.undo();
    await tick(80);
    const gridUndone = t.getGrid(q.root.querySelector('table'));
    check(JSON.stringify(gridUndone.slots) === JSON.stringify(beforeGrid.slots), 'undo restores cell ids/grid');
    check(
      JSON.stringify(gridUndone.anchors.map((a) => [a.tableId, a.cellId, a.row, a.col, a.rowspan, a.colspan])) ===
        JSON.stringify(beforeGrid.anchors.map((a) => [a.tableId, a.cellId, a.row, a.col, a.rowspan, a.colspan])),
      'undo restores anchor identities and geometry',
    );
    check(gridUndone.anchors.length === 6, 'undo restores six cells');
    check(q.root.querySelectorAll('td').length === 6, 'undo restores six TDs');
    check(q.getText() === beforeText, 'undo restores full text content');
    const selUndone = q.getSelection();
    check(!!selUndone, 'selection exists after undo');
    check(selUndone.index === caretIndex, `undo restores original selection index (got ${selUndone?.index}, want ${caretIndex})`);

    history.redo();
    await tick(80);
    const gridRedone = t.getGrid(q.root.querySelector('table'));
    check(gridRedone.slots[0][0] === 'u00' && gridRedone.slots[0][1] === 'u00', 'redo re-applies merge');
    check(gridRedone.anchors.find((a) => a.cellId === 'u00')?.colspan === 2, 'redo restores span');
    check(q.root.textContent.includes('零点') && q.root.textContent.includes('一点'), 'redo restores merged content');
  });

  test('split is one undo step and undo restores the merged cell', async () => {
    const T1 = 'tbl-split-history';
    const { q } = await loadTable(api, [
      cell(descriptor(T1, 'z00', 0, 0, 2, 1), [p('合并内容A'), p('合并内容B')]),
      cell(descriptor(T1, 'z01', 0, 1), [p('Z01')]),
      cell(descriptor(T1, 'z11', 1, 1), [p('Z11')]),
    ]);
    const t = q.getModule('table');
    const history = q.getModule('history');
    history.clear();
    await tick();
    const beforeJson = tableJson(q);
    const undoBefore = history.stack.undo.length;

    check(t.splitCell(q.root.querySelector('table'), 1, 0) === true, 'split true');
    check(history.stack.undo.length === undoBefore + 1, 'split is one undo step');
    await tick(40);
    check(t.getGrid(q.root.querySelector('table')).anchors.length === 4, 'split produced four anchors');

    history.undo();
    await tick(60);
    check(tableJson(q) === beforeJson, 'split undo restores merged Delta');
    const grid = t.getGrid(q.root.querySelector('table'));
    const z = grid.anchors.find((a) => a.cellId === 'z00');
    check(!!z && z.rowspan === 2 && z.colspan === 1, 'undo restores merged span identity');
    check(q.root.querySelector('td[data-cell-id="z00"][rowspan="2"]') != null, 'undo restores rowspan DOM');
    check(q.root.textContent.includes('合并内容A') && q.root.textContent.includes('合并内容B'), 'undo restores content');
  });

  // ---------------------------------------------------------------------------
  // 11. Plain table row/column operations keep working; span tables reject
  // ---------------------------------------------------------------------------
  test('plain tables support insert/delete row and column', async () => {
    const T1 = 'tbl-rc';
    const { q } = await loadTable(api, [
      cell(descriptor(T1, 'r0c0', 0, 0), [p('00')]),
      cell(descriptor(T1, 'r0c1', 0, 1), [p('01')]),
      cell(descriptor(T1, 'r1c0', 1, 0), [p('10')]),
      cell(descriptor(T1, 'r1c1', 1, 1), [p('11')]),
    ]);
    const t = q.getModule('table');
    const gridIds = () => t.getGrid(q.root.querySelector('table')).anchors;

    selectCellById(api, q, 'r0c0');
    await tick();
    check(t.insertRowBelow() === true, 'insertRowBelow ok');
    await tick();
    let grid = t.getGrid(q.root.querySelector('table'));
    check(grid.rows === 3 && grid.cols === 2 && grid.anchors.length === 6, 'row inserted: 3x2');
    check(q.root.querySelectorAll('tr').length === 3, 'three TRs');
    check(grid.anchors.some((a) => a.cellId === 'r0c0' && a.row === 0 && a.col === 0), 'r0c0 stays at origin');
    // The new row occupies logical row 1; remember its col-0 cell id.
    const newRowCell = grid.anchors.find((a) => a.row === 1 && a.col === 0);
    check(!!newRowCell && newRowCell.cellId !== 'r0c0', 'new row has a fresh cell id');

    selectCellById(api, q, 'r0c0');
    await tick();
    check(t.insertColumnRight() === true, 'insertColumnRight ok');
    await tick();
    grid = t.getGrid(q.root.querySelector('table'));
    check(grid.rows === 3 && grid.cols === 3 && grid.anchors.length === 9, 'column inserted: 3x3');
    // Original r0c1 shifted to col 2; the brand-new column is col 1.
    check(grid.anchors.some((a) => a.cellId === 'r0c1' && a.col === 2), 'original column shifted right');
    const newColTop = grid.anchors.find((a) => a.row === 0 && a.col === 1);
    check(!!newColTop, 'new column has a top cell');

    // Delete the freshly added column (selection inside its top cell).
    selectCellById(api, q, newColTop.cellId);
    await tick();
    check(t.deleteColumn() === true, 'deleteColumn ok');
    await tick();
    grid = t.getGrid(q.root.querySelector('table'));
    check(grid.cols === 2 && grid.anchors.length === 6, 'added column removed: back to 2 cols');
    check(grid.anchors.some((a) => a.cellId === 'r0c1' && a.row === 0 && a.col === 1), 'r0c1 back at (0,1)');

    // Delete the freshly added row (selection inside its col-0 cell).
    const rowCellNow = t.getGrid(q.root.querySelector('table')).anchors.find((a) => a.row === 1 && a.col === 0);
    selectCellById(api, q, rowCellNow.cellId);
    await tick();
    check(t.deleteRow() === true, 'deleteRow ok');
    await tick();
    grid = t.getGrid(q.root.querySelector('table'));
    check(grid.rows === 2 && grid.cols === 2 && grid.anchors.length === 4, 'added row removed: back to 2x2');
    for (const [id, r, c] of [['r0c0', 0, 0], ['r0c1', 0, 1], ['r1c0', 1, 0], ['r1c1', 1, 1]]) {
      const anchor = grid.anchors.find((a) => a.cellId === id);
      check(!!anchor && anchor.row === r && anchor.col === c, `original cell ${id} restored at (${r},${c})`);
    }
    check(q.getText().includes('00') && q.getText().includes('11'), 'original row/col content intact');
  });

  test('row/column ops on spanned tables are rejected without state change', async () => {
    const T1 = 'tbl-rc-span';
    const { q } = await loadTable(api, [
      cell(descriptor(T1, 's00', 0, 0, 2, 2), [p('SPAN')]),
      cell(descriptor(T1, 's02', 0, 2), [p('02')]),
      cell(descriptor(T1, 's12', 1, 2), [p('12')]),
      cell(descriptor(T1, 's20', 2, 0), [p('20')]),
      cell(descriptor(T1, 's21', 2, 1), [p('21')]),
      cell(descriptor(T1, 's22', 2, 2), [p('22')]),
    ]);
    const t = q.getModule('table');
    const before = tableJson(q);
    check(t.insertRowBelow() === false, 'insert row rejected on span table');
    check(t.insertRowAbove() === false, 'insert row above rejected');
    check(t.insertColumnRight() === false, 'insert column rejected');
    check(t.deleteRow() === false, 'delete row rejected');
    check(t.deleteColumn() === false, 'delete column rejected');
    check(tableJson(q) === before, 'span table unchanged after rejected row/col ops');
    const grid = t.getGrid(q.root.querySelector('table'));
    check(grid.rows === 3 && grid.cols === 3 && grid.anchors.length === 6, 'span grid intact');
  });

  // ---------------------------------------------------------------------------
  // 12. Multiple tables in one document keep distinct tableIds
  // ---------------------------------------------------------------------------
  test('distinct tables in one document have distinct tableIds', async () => {
    const { Quill, createEditor } = api;
    const host = document.createElement('div');
    document.body.appendChild(host);
    const q = createEditor(host);
    const Delta = Quill.import('delta');
    const d = new Delta();
    d.insert('标题段落\n');
    const tA = descriptor('tbl-A', 'a0', 0, 0);
    d.insert('A'); d.insert('\n', { table: tA });
    d.insert('中间段落\n');
    const tB = descriptor('tbl-B', 'b0', 0, 0);
    d.insert('B'); d.insert('\n', { table: tB });
    q.setContents(d);
    await tick(60);
    const tables = q.root.querySelectorAll('table');
    check(tables.length === 2, 'two tables rendered');
    const t = q.getModule('table');
    const gA = t.getGrid(tables[0]);
    const gB = t.getGrid(tables[1]);
    check(gA.anchors[0].tableId === 'tbl-A' && gB.anchors[0].tableId === 'tbl-B', 'tableIds distinct and preserved');
    check(q.root.textContent.includes('标题段落') && q.root.textContent.includes('中间段落'), 'surrounding paragraphs preserved');
  });

  // Run all cases, isolating failures so the local runner can report them.
  let failures = 0;
  for (const c of cases) {
    try {
      await c.fn();
    } catch (error) {
      failures += 1;
      check(false, `CASE "${c.name}" failed: ${error && error.stack ? error.stack.split('\n').slice(0, 4).join(' | ') : error}`);
    }
  }
  check(failures === 0, `all ${cases.length} feature cases passed (${failures} failed)`);
}

export { run };
export default { run };
