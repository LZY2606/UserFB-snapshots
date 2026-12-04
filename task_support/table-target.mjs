// Regression for the public `moveCellArea` command. The scenario drives
// the command only through its compiled public export (api.moveCellArea)
// and checks node JSON, TableMap, selection, dispatch counts, dry-run
// parity, undo/redo, nested tables and the surrounding document.

export async function run({ api, load, check }) {
  const { Schema, Fragment } = load('prosemirror-model');
  const { EditorState } = load('prosemirror-state');
  const { history, undo, redo } = load('prosemirror-history');

  const makeSchema = (cellContent) =>
    new Schema({
      nodes: {
        doc: { content: 'block+' },
        paragraph: { content: 'inline*', group: 'block' },
        text: { group: 'inline' },
        ...api.tableNodes({
          tableGroup: 'block',
          cellContent,
          cellAttributes: {
            tag: {
              default: null,
              getFromDOM: () => null,
              setDOMAttr: () => {},
            },
          },
        }),
      },
      marks: { strong: {} },
    });

  const schema = makeSchema('paragraph+');
  const blockSchema = makeSchema('block+');
  const strong = schema.marks.strong.create();

  const para = (text, bold) =>
    schema.nodes.paragraph.create(
      null,
      text ? schema.text(text, bold ? [strong] : null) : null,
    );
  const cell = (text, attrs = {}) =>
    schema.nodes.table_cell.create(attrs, Fragment.from([para(text, attrs.bold)]));
  const header = (text, attrs = {}) =>
    schema.nodes.table_header.create(attrs, Fragment.from([para(text)]));
  const row = (cells) => schema.nodes.table_row.create(null, cells);
  const table = (rows) => schema.nodes.table.create(null, rows);

  // A readable, order-independent signature of the whole logical grid.
  const gridSignature = (tbl) => {
    const map = api.TableMap.get(tbl);
    const rows = [];
    for (let r = 0; r < map.height; r++) {
      const line = [];
      for (let c = 0; c < map.width; c++) {
        const node = tbl.nodeAt(map.map[r * map.width + c]);
        const first = node.content.child(0);
        const bold =
          first && first.childCount
            ? first.child(0).marks.some((m) => m.type.name === 'strong')
            : false;
        line.push([
          node.textContent,
          node.type.name === 'table_header' ? 'th' : 'td',
          node.attrs.colspan,
          node.attrs.rowspan,
          node.attrs.colwidth,
          node.attrs.tag,
          bold,
        ]);
      }
      rows.push(line);
    }
    return { width: map.width, height: map.height, problems: map.problems, rows };
  };

  const tablePosOf = (doc) => {
    let pos = -1;
    doc.descendants((node, p) => {
      if (pos < 0 && node.type.name === 'table') pos = p;
    });
    return pos;
  };

  const selectionRect = (state) => {
    const sel = state.selection;
    const start = sel.$anchorCell.start(-1);
    return api.TableMap.get(sel.$anchorCell.node(-1)).rectBetween(
      sel.$anchorCell.pos - start,
      sel.$headCell.pos - start,
    );
  };

  // Run the public command, recording dispatch count and step count.
  function execute(state, options) {
    let dispatches = 0;
    let steps = 0;
    const command = api.moveCellArea(options);
    const dryResult = command(state);
    const result = command(state, (tr) => {
      dispatches++;
      steps = tr.steps.length;
      state = state.apply(tr);
    });
    let tbl = null;
    state.doc.descendants((node) => {
      if (!tbl && node.type.name === 'table') tbl = node;
    });
    return { state, dryResult, result, dispatches, steps, table: tbl };
  }

  // ---------------------------------------------------------------------------
  // 1. Overlapping move: one row A B C D, move cols [0,3) to col 1.
  //    Must yield (empty) A B C, computed from the pre-change grid.
  // ---------------------------------------------------------------------------
  const s1 = table([row(['A', 'B', 'C', 'D'].map((t) => cell(t)))]);
  let state = EditorState.create({ schema, doc: schema.nodes.doc.create(null, [s1]) });
  const s1Pos = tablePosOf(state.doc);
  const s1Before = state.doc.toJSON();

  const s1Options = {
    tablePos: s1Pos,
    source: { left: 0, top: 0, right: 3, bottom: 1 },
    target: { left: 1, top: 0 },
  };
  const s1Dry = api.moveCellArea(s1Options)(state);
  check(s1Dry, true, 'overlap move dry-run returns true');
  check(state.doc.toJSON(), s1Before, 'dry-run leaves the document untouched');

  const r1 = execute(state, s1Options);
  state = r1.state;
  check(r1.result, true, 'overlap move executes and returns true');
  check(r1.dryResult, true, 'dry-run and execution agree on the return value');
  check(r1.dispatches, 1, 'overlap move dispatches exactly once');
  check(r1.steps, 1, 'overlap move produces a single transaction step');

  // ProseMirror stores node attributes on a null-prototype object, so the
  // expected fixtures use the same prototype for deepStrictEqual.
  const cellAttrsJson = () =>
    Object.assign(Object.create(null), {
      colspan: 1,
      rowspan: 1,
      colwidth: null,
      tag: null,
    });
  const emptyCellJson = () => ({
    type: 'table_cell',
    attrs: cellAttrsJson(),
    content: [{ type: 'paragraph' }],
  });
  const textCellJson = (text) => ({
    type: 'table_cell',
    attrs: cellAttrsJson(),
    content: [
      { type: 'paragraph', content: [{ type: 'text', text }] },
    ],
  });
  check(
    r1.table.toJSON(),
    {
      type: 'table',
      content: [
        {
          type: 'table_row',
          content: [
            emptyCellJson(),
            textCellJson('A'),
            textCellJson('B'),
            textCellJson('C'),
          ],
        },
      ],
    },
    'overlap move node JSON is empty A B C',
  );

  const s1Map = api.TableMap.get(r1.table);
  check([s1Map.width, s1Map.height], [4, 1], 'overlap keeps grid dimensions');
  check(s1Map.map, [1, 5, 10, 15], 'overlap TableMap points at four distinct cells');
  check(s1Map.problems, null, 'overlap table reports no TableMap problems');
  check(
    api.fixTables(state),
    undefined,
    'overlap table needs no fixTables repair transaction',
  );
  check(state.selection instanceof api.CellSelection, true, 'result uses a CellSelection');
  check(
    selectionRect(state),
    { left: 1, top: 0, right: 4, bottom: 1 },
    'CellSelection covers the full target area',
  );
  check(
    state.selection.toJSON(),
    { type: 'cell', anchor: 6, head: 16 },
    'CellSelection anchor/head target the moved corners',
  );

  // ---------------------------------------------------------------------------
  // 2. One original cell crosses both area boundaries: a colspan-4 cell is
  //    sliced by source and target vertical boundaries.
  // ---------------------------------------------------------------------------
  const s2 = table([
    row([cell('X', { colspan: 4 })]),
    row(['E', 'F', 'G', 'H'].map((t) => cell(t))),
  ]);
  state = EditorState.create({ schema, doc: schema.nodes.doc.create(null, [s2]) });
  const r2 = execute(state, {
    tablePos: tablePosOf(state.doc),
    source: { left: 1, top: 0, right: 3, bottom: 2 },
    target: { left: 2, top: 0 },
  });
  check(
    gridSignature(r2.table),
    {
      width: 4,
      height: 2,
      problems: null,
      rows: [
        [
          ['X', 'td', 1, 1, null, null, false],
          ['', 'td', 1, 1, null, null, false],
          ['', 'td', 1, 1, null, null, false],
          ['', 'td', 1, 1, null, null, false],
        ],
        [
          ['E', 'td', 1, 1, null, null, false],
          ['', 'td', 1, 1, null, null, false],
          ['F', 'td', 1, 1, null, null, false],
          ['G', 'td', 1, 1, null, null, false],
        ],
      ],
    },
    'colspan cell crossing both rectangles is split, moved and emptied',
  );

  // ---------------------------------------------------------------------------
  // 3. Bidirectional spans with independent rich text and unequal colwidth.
  //    A 2x2 header (two paragraphs) plus ordinary cells on a 4x3 grid.
  // ---------------------------------------------------------------------------
  const richHeader = schema.nodes.table_header.create(
    { colspan: 2, rowspan: 2, colwidth: [10, 20], tag: 'big' },
    Fragment.from([para('P1'), para('P2')]),
  );
  const s3 = table([
    row([
      richHeader,
      cell('C', { colwidth: [30] }),
      cell('D', { colwidth: [40] }),
    ]),
    row([cell('E', { colwidth: [30], bold: true }), cell('F', { colwidth: [40] })]),
    row([
      cell('G', { colwidth: [10] }),
      cell('H', { colwidth: [20] }),
      cell('I', { colwidth: [30] }),
      cell('J', { colwidth: [40] }),
    ]),
  ]);
  state = EditorState.create({ schema, doc: schema.nodes.doc.create(null, [s3]) });
  const r3 = execute(state, {
    tablePos: tablePosOf(state.doc),
    source: { left: 1, top: 1, right: 3, bottom: 3 },
    target: { left: 2, top: 0 },
  });
  check(
    gridSignature(r3.table),
    {
      width: 4,
      height: 3,
      problems: null,
      rows: [
        [
          ['P1P2', 'th', 1, 1, [10], 'big', false],
          ['', 'th', 1, 1, [20], 'big', false],
          ['', 'th', 1, 1, [30], 'big', false],
          ['E', 'td', 1, 1, [40], null, true],
        ],
        [
          ['', 'th', 1, 1, [10], 'big', false],
          ['', 'th', 1, 1, [20], 'big', false],
          ['H', 'td', 1, 1, [30], null, false],
          ['I', 'td', 1, 1, [40], null, false],
        ],
        [
          ['G', 'td', 1, 1, [10], null, false],
          ['', 'td', 1, 1, [20], null, false],
          ['', 'td', 1, 1, [30], null, false],
          ['J', 'td', 1, 1, [40], null, false],
        ],
      ],
    },
    'two-axis span move keeps types, custom attrs and destination colwidths',
  );
  // The header rich text survives whole (never split into string pieces) and
  // stays on the fragment owning the original top-left grid point.
  const s3Map = api.TableMap.get(r3.table);
  const movedHeader = r3.table.nodeAt(s3Map.map[0]);
  check(movedHeader.childCount, 2, 'moved header keeps both rich paragraphs');
  check(
    movedHeader.content.child(0).textContent,
    'P1',
    'first rich paragraph content is preserved verbatim',
  );
  // Widths follow the destination logical column, not the source column.
  const movedE = r3.table.nodeAt(s3Map.map[3]);
  check(movedE.attrs.colwidth, [40], 'moved cell takes the destination column width');
  check(movedE.textContent, 'E', 'bold cell content travelled with its fragment');

  // ---------------------------------------------------------------------------
  // 4. History: one undo restores the full original table and selection,
  //    redo reproduces the same result.
  // ---------------------------------------------------------------------------
  const histTable = table([row(['A', 'B', 'C', 'D'].map((t) => cell(t)))]);
  let hstate = EditorState.create({
    schema,
    doc: schema.nodes.doc.create(null, [histTable]),
    plugins: [history()],
  });
  const hPos = tablePosOf(hstate.doc);
  const hMap = api.TableMap.get(hstate.doc.firstChild);
  hstate = hstate.apply(
    hstate.tr.setSelection(
      new api.CellSelection(
        hstate.doc.resolve(hPos + 1 + hMap.map[0]),
        hstate.doc.resolve(hPos + 1 + hMap.map[1]),
      ),
    ),
  );
  const originalDocJson = hstate.doc.toJSON();
  const originalSelJson = hstate.selection.toJSON();
  api.moveCellArea({
    tablePos: hPos,
    source: { left: 0, top: 0, right: 3, bottom: 1 },
    target: { left: 1, top: 0 },
  })(hstate, (tr) => (hstate = hstate.apply(tr)));
  const movedDocJson = hstate.doc.toJSON();
  const movedSelJson = hstate.selection.toJSON();
  check(
    hstate.selection instanceof api.CellSelection,
    true,
    'history run ends in a CellSelection',
  );
  check(undo(hstate, (tr) => (hstate = hstate.apply(tr))), true, 'undo is available');
  check(hstate.doc.toJSON(), originalDocJson, 'undo restores the full original table');
  check(hstate.selection.toJSON(), originalSelJson, 'undo restores the original selection');
  check(redo(hstate, (tr) => (hstate = hstate.apply(tr))), true, 'redo is available');
  check(hstate.doc.toJSON(), movedDocJson, 'redo reproduces the moved table');
  check(hstate.selection.toJSON(), movedSelJson, 'redo reproduces the target selection');

  // ---------------------------------------------------------------------------
  // 5. In-place move and illegal coordinates return false and never dispatch;
  //    dry-run and the real call report the same boolean.
  // ---------------------------------------------------------------------------
  const invalidTable = table([
    row(['A', 'B', 'C'].map((t) => cell(t))),
    row(['D', 'E', 'F'].map((t) => cell(t))),
  ]);
  state = EditorState.create({
    schema,
    doc: schema.nodes.doc.create(null, [invalidTable]),
  });
  const iPos = tablePosOf(state.doc);
  const baseSource = { left: 0, top: 0, right: 1, bottom: 1 };
  const illegal = [
    ['empty rectangle', {
      tablePos: iPos,
      source: { left: 1, top: 0, right: 1, bottom: 1 },
      target: { left: 0, top: 0 },
    }],
    ['target out of bounds', {
      tablePos: iPos,
      source: baseSource,
      target: { left: 3, top: 0 },
    }],
    ['source out of bounds', {
      tablePos: iPos,
      source: { left: 0, top: 0, right: 1, bottom: 3 },
      target: { left: 0, top: 0 },
    }],
    ['non-integer source coordinate', {
      tablePos: iPos,
      source: { left: 0.5, top: 0, right: 1, bottom: 1 },
      target: { left: 1, top: 0 },
    }],
    ['non-integer target coordinate', {
      tablePos: iPos,
      source: baseSource,
      target: { left: 1.5, top: 0 },
    }],
    ['in-place move', {
      tablePos: iPos,
      source: baseSource,
      target: { left: 0, top: 0 },
    }],
    ['position without a table', {
      tablePos: iPos + 99,
      source: baseSource,
      target: { left: 1, top: 0 },
    }],
  ];
  for (const [label, options] of illegal) {
    let dispatches = 0;
    const dry = api.moveCellArea(options)(state);
    const ran = api.moveCellArea(options)(state, () => dispatches++);
    check([dry, ran, dispatches], [false, false, 0], 'rejected: ' + label);
  }

  // A table carrying TableMap problems is rejected as well.
  const problemTable = table([
    row([cell('X', { colspan: 3 }), cell('Y')]),
    row([cell('Z', { colspan: 2 })]),
  ]);
  const problemState = EditorState.create({
    schema,
    doc: schema.nodes.doc.create(null, [problemTable]),
  });
  check(
    api.TableMap.get(problemTable).problems !== null,
    true,
    'malformed fixture really exposes TableMap problems',
  );
  let problemDispatches = 0;
  const problemResult = api.moveCellArea({
    tablePos: tablePosOf(problemState.doc),
    source: { left: 0, top: 0, right: 1, bottom: 1 },
    target: { left: 1, top: 0 },
  })(problemState, () => problemDispatches++);
  check(
    [problemResult, problemDispatches],
    [false, 0],
    'table with TableMap problems is rejected without dispatch',
  );

  // ---------------------------------------------------------------------------
  // 6. Nested tables, paragraphs around the table, and marks survive and the
  //    document outside the table is byte-for-byte unchanged.
  // ---------------------------------------------------------------------------
  const bPara = (text) =>
    blockSchema.nodes.paragraph.create(null, text ? blockSchema.text(text) : null);
  const bCell = (text, attrs = {}) =>
    blockSchema.nodes.table_cell.create(
      attrs,
      Fragment.from([bPara(text)]),
    );
  const bRow = (cells) => blockSchema.nodes.table_row.create(null, cells);
  const bTable = (rows) => blockSchema.nodes.table.create(null, rows);
  const inner = bTable([bRow([bCell('n1'), bCell('n2')])]);
  const host = bCell('A');
  const nestedCell = host.type.create(
    host.attrs,
    host.content.append(Fragment.from(inner)),
  );
  const outer = bTable([
    bRow([nestedCell, bCell('B'), bCell('C')]),
  ]);
  const lead = bPara('before');
  const tail = bPara('after');
  let nstate = EditorState.create({
    schema: blockSchema,
    doc: blockSchema.nodes.doc.create(null, [lead, outer, tail]),
    plugins: [history()],
  });
  const nPos = (() => {
    let p = -1;
    nstate.doc.descendants((node, pos) => {
      if (p < 0 && node.type.name === 'table') p = pos;
    });
    return p;
  })();
  const beforeJson = nstate.doc.toJSON();
  let nDispatches = 0;
  const nRan = api.moveCellArea({
    tablePos: nPos,
    source: { left: 0, top: 0, right: 2, bottom: 1 },
    target: { left: 1, top: 0 },
  })(nstate, (tr) => {
    nDispatches++;
    nstate = nstate.apply(tr);
  });
  check([nRan, nDispatches], [true, 1], 'nested-table move runs in one dispatch');
  check(
    [nstate.doc.firstChild.textContent, nstate.doc.lastChild.textContent],
    ['before', 'after'],
    'paragraphs before and after the table are untouched',
  );
  let tableCount = 0;
  nstate.doc.descendants((node) => {
    if (node.type.name === 'table') tableCount++;
  });
  check(tableCount, 2, 'nested table node is retained inside its host cell');
  check(
    nstate.doc.textContent.includes('n1') &&
      nstate.doc.textContent.includes('n2'),
    true,
    'nested table content is preserved verbatim',
  );
  check(
    api.fixTables(nstate),
    undefined,
    'nested-table result needs no fixTables repair',
  );
  check(
    undo(nstate, (tr) => (nstate = nstate.apply(tr))) &&
      JSON.stringify(nstate.doc.toJSON()) === JSON.stringify(beforeJson),
    true,
    'single undo restores the document including nested table and paragraphs',
  );

  // ---------------------------------------------------------------------------
  // 7. A boundary segment must not touch cells outside the two rectangles.
  //    A colspan-4 header on row 0 crosses the cut coordinates, but the move
  //    only spans lower rows, so the header must remain a single unsplit cell.
  // ---------------------------------------------------------------------------
  const segTable = table([
    row([cell('N', { colspan: 4 })]),
    row(['a', 'b', 'c', 'd'].map((t) => cell(t))),
    row(['e', 'f', 'g', 'h'].map((t) => cell(t))),
  ]);
  state = EditorState.create({
    schema,
    doc: schema.nodes.doc.create(null, [segTable]),
  });
  const r7 = execute(state, {
    tablePos: tablePosOf(state.doc),
    source: { left: 1, top: 1, right: 3, bottom: 3 },
    target: { left: 2, top: 1 },
  });
  check(r7.dispatches, 1, 'segment-scoped move dispatches once');
  check(
    gridSignature(r7.table),
    {
      width: 4,
      height: 3,
      problems: null,
      rows: [
        [
          ['N', 'td', 4, 1, null, null, false],
          ['N', 'td', 4, 1, null, null, false],
          ['N', 'td', 4, 1, null, null, false],
          ['N', 'td', 4, 1, null, null, false],
        ],
        [
          ['a', 'td', 1, 1, null, null, false],
          ['', 'td', 1, 1, null, null, false],
          ['b', 'td', 1, 1, null, null, false],
          ['c', 'td', 1, 1, null, null, false],
        ],
        [
          ['e', 'td', 1, 1, null, null, false],
          ['', 'td', 1, 1, null, null, false],
          ['f', 'td', 1, 1, null, null, false],
          ['g', 'td', 1, 1, null, null, false],
        ],
      ],
    },
    'cells beyond the boundary segments are never split',
  );
  check(
    r7.table.child(0).childCount,
    1,
    'the untouched colspan-4 header stays one cell in its row',
  );

  // ---------------------------------------------------------------------------
  // 8. The target's bottom-right corner can be covered by a moved rowspan
  //    cell that starts on the target's top row. The selection must resolve to
  //    the covering cell via the TableMap slots, not a row-relative position
  //    that skips cells originating on earlier rows.
  // ---------------------------------------------------------------------------
  const spanSelTable = table([
    row([cell('A'), cell('B', { rowspan: 2 }), cell('C')]),
    row([cell('D'), cell('E')]),
    row(['F', 'G', 'H'].map((t) => cell(t))),
  ]);
  state = EditorState.create({
    schema,
    doc: schema.nodes.doc.create(null, [spanSelTable]),
  });
  const r8 = execute(state, {
    tablePos: tablePosOf(state.doc),
    source: { left: 0, top: 0, right: 2, bottom: 2 },
    target: { left: 1, top: 0 },
  });
  state = r8.state;
  check(r8.dispatches, 1, 'rowspan-corner move dispatches once');
  check(
    gridSignature(r8.table),
    {
      width: 3,
      height: 3,
      problems: null,
      rows: [
        [
          ['', 'td', 1, 1, null, null, false],
          ['A', 'td', 1, 1, null, null, false],
          ['B', 'td', 1, 2, null, null, false],
        ],
        [
          ['', 'td', 1, 1, null, null, false],
          ['D', 'td', 1, 1, null, null, false],
          ['B', 'td', 1, 2, null, null, false],
        ],
        [
          ['F', 'td', 1, 1, null, null, false],
          ['G', 'td', 1, 1, null, null, false],
          ['H', 'td', 1, 1, null, null, false],
        ],
      ],
    },
    'moved rowspan cell covers the target corner without extra cells',
  );
  check(
    state.selection instanceof api.CellSelection,
    true,
    'rowspan-corner result still resolves to a CellSelection',
  );
  check(
    selectionRect(state),
    { left: 1, top: 0, right: 3, bottom: 2 },
    'selection spans the whole target even at a rowspan-covered corner',
  );
  check(
    api.fixTables(state),
    undefined,
    'rowspan-corner table needs no fixTables repair',
  );

  // ---------------------------------------------------------------------------
  // 9. Column widths belong to the logical columns, not the text. Only column 0
  //    has a width. Moving its cell to an unwidth column must drop its width,
  //    the emptied cell keeps column 0's width, and unset columns read as 0 so
  //    a fully-unwidth cell reports colwidth null.
  // ---------------------------------------------------------------------------
  const widthTable = table([
    row([
      cell('X', { colwidth: [50] }),
      cell('Y', { colspan: 2 }),
    ]),
  ]);
  state = EditorState.create({
    schema,
    doc: schema.nodes.doc.create(null, [widthTable]),
  });
  const r9 = execute(state, {
    tablePos: tablePosOf(state.doc),
    source: { left: 0, top: 0, right: 1, bottom: 1 },
    target: { left: 2, top: 0 },
  });
  state = r9.state;
  check(
    gridSignature(r9.table),
    {
      width: 3,
      height: 1,
      problems: null,
      rows: [
        [
          ['', 'td', 1, 1, [50], null, false],
          ['Y', 'td', 1, 1, null, null, false],
          ['X', 'td', 1, 1, null, null, false],
        ],
      ],
    },
    'colwidth stays with the logical column instead of following the text',
  );
  check(
    api.fixTables(state),
    undefined,
    'partial-width table needs no fixTables repair',
  );

  // ---------------------------------------------------------------------------
  // 10. A hole left in the source-only area inherits the type and custom
  //     attributes of the cell originally at that slot, with span reset to 1.
  //     Here an emptied header slot stays a header and an emptied body slot
  //     stays a normal cell.
  // ---------------------------------------------------------------------------
  const headerHoleTable = table([
    row([header('H1', { tag: 'h' }), header('H2')]),
    row([cell('a'), cell('b')]),
  ]);
  state = EditorState.create({
    schema,
    doc: schema.nodes.doc.create(null, [headerHoleTable]),
  });
  const r10 = execute(state, {
    tablePos: tablePosOf(state.doc),
    source: { left: 0, top: 0, right: 1, bottom: 2 },
    target: { left: 1, top: 0 },
  });
  state = r10.state;
  check(
    gridSignature(r10.table),
    {
      width: 2,
      height: 2,
      problems: null,
      rows: [
        [
          ['', 'th', 1, 1, null, 'h', false],
          ['H1', 'th', 1, 1, null, 'h', false],
        ],
        [
          ['', 'td', 1, 1, null, null, false],
          ['a', 'td', 1, 1, null, null, false],
        ],
      ],
    },
    'holes inherit the original slot cell type and custom attributes at span 1',
  );
  check(
    api.fixTables(state),
    undefined,
    'header-hole table needs no fixTables repair',
  );

  console.log('TARGET_TABLE moveCellArea overlap span_split colwidth history reject nested');
}
