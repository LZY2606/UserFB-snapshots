// Implementation of `moveCellArea`, which moves a rectangular area of
// the logical grid onto another (same-sized) area inside one table,
// allowing the two areas to overlap. Because the areas may cut through
// colspan/rowspan cells, the original cells are first split into
// rectangular fragments along every horizontal and vertical boundary
// of the two rectangles. The move is then computed entirely from the
// grid captured before the transaction, so that reading the source
// content and clearing it can never interfere with each other.

import type { Node } from 'prosemirror-model';

import { TableMap } from '../tablemap';
import type { Rect } from '../tablemap';
import type { CellAttrs } from '../util';

interface CellFragment {
  rect: Rect;
  type: Node['type'];
  attrs: CellAttrs;
  content: Node['content'];
  marks: Node['marks'];
  // Whether this fragment owns the rich text of the original cell.
  // Only the fragment containing the cell's original top-left grid
  // point keeps the content; the other fragments start empty.
  hasContent: boolean;
}

function isInt(value: unknown): value is number {
  return typeof value == 'number' && Number.isInteger(value);
}

function inRect(rect: Rect, col: number, row: number): boolean {
  return (
    col >= rect.left && col < rect.right && row >= rect.top && row < rect.bottom
  );
}

// Effective width of a logical column in the original table: the width
// assigned to the column, or 0 when no cell sets an explicit width for
// it. A valid table reports the same width for a column in every cell
// that spans it.
function effectiveColWidth(table: Node, map: TableMap, col: number): number {
  for (let row = 0; row < map.height; row++) {
    const pos = map.map[row * map.width + col];
    const cell = table.nodeAt(pos);
    const colwidth = cell?.attrs.colwidth as number[] | null | undefined;
    if (colwidth) {
      const width = colwidth[col - map.colCount(pos)];
      if (width) return width;
    }
  }
  return 0;
}

// A cutting line. Horizontal lines live at a row coordinate and span
// columns [from, to); vertical lines live at a column coordinate and
// span rows [from, to). A cell is only cut when its interior meets the
// line segment with positive length.
interface BoundLine {
  coord: number;
  from: number;
  to: number;
}

// Merge boundary segments that share a coordinate into one segment
// covering their union, dropping lines on the grid's outer edges.
function buildBoundLines(
  edges: { coord: number; from: number; to: number }[],
  limit: number,
): BoundLine[] {
  const byCoord = new Map<number, BoundLine>();
  for (const edge of edges) {
    if (edge.coord <= 0 || edge.coord >= limit) continue;
    const existing = byCoord.get(edge.coord);
    if (!existing) {
      byCoord.set(edge.coord, {
        coord: edge.coord,
        from: edge.from,
        to: edge.to,
      });
    } else {
      existing.from = Math.min(existing.from, edge.from);
      existing.to = Math.max(existing.to, edge.to);
    }
  }
  return [...byCoord.values()].sort((a, b) => a.coord - b.coord);
}

// Split the original table cells into rectangular fragments along the
// given boundary segments. All horizontal boundaries are handled before
// the vertical ones, and boundaries of the same direction are handled in
// ascending coordinate order. A cell is only split when the boundary
// segment has a positive-length intersection with its interior; cells
// beyond the segment are left untouched.
function fragmentTable(
  table: Node,
  map: TableMap,
  hBounds: BoundLine[],
  vBounds: BoundLine[],
): CellFragment[] {
  let fragments: CellFragment[] = [];
  for (let row = 0; row < map.height; row++) {
    for (let col = 0; col < map.width; col++) {
      const index = row * map.width + col;
      const pos = map.map[index];
      // Only visit each original cell once, at its top-left slot.
      if (row > 0 && map.map[index - map.width] == pos) continue;
      if (col > 0 && map.map[index - 1] == pos) continue;
      const cell = table.nodeAt(pos);
      if (!cell) continue;
      fragments.push({
        rect: map.findCell(pos),
        type: cell.type,
        attrs: { ...(cell.attrs as CellAttrs) },
        content: cell.content,
        marks: cell.marks,
        hasContent: true,
      });
    }
  }

  for (const bound of hBounds) {
    const next: CellFragment[] = [];
    for (const fragment of fragments) {
      const { rect } = fragment;
      const crossesSegment = rect.left < bound.to && rect.right > bound.from;
      if (
        bound.coord > rect.top &&
        bound.coord < rect.bottom &&
        crossesSegment
      ) {
        next.push({ ...fragment, rect: { ...rect, bottom: bound.coord } });
        next.push({
          ...fragment,
          hasContent: false,
          rect: { ...rect, top: bound.coord },
        });
      } else {
        next.push(fragment);
      }
    }
    fragments = next;
  }

  for (const bound of vBounds) {
    const next: CellFragment[] = [];
    for (const fragment of fragments) {
      const { rect } = fragment;
      const crossesSegment = rect.top < bound.to && rect.bottom > bound.from;
      if (
        bound.coord > rect.left &&
        bound.coord < rect.right &&
        crossesSegment
      ) {
        next.push({ ...fragment, rect: { ...rect, right: bound.coord } });
        next.push({
          ...fragment,
          hasContent: false,
          rect: { ...rect, left: bound.coord },
        });
      } else {
        next.push(fragment);
      }
    }
    fragments = next;
  }

  return fragments;
}

// Build the moved table node from the pre-change fragments. The result
// is computed entirely from the untouched grid: source fragments move
// onto the target offset, target fragments are overwritten by whatever
// lands on them, and everything outside both areas stays in place.
export function buildMovedCellAreaTable(
  table: Node,
  source: Rect,
  target: Rect,
): Node {
  const map = TableMap.get(table);
  const width = map.width;
  const height = map.height;
  const areaWidth = source.right - source.left;
  const areaHeight = source.bottom - source.top;
  const targetRight = target.left + areaWidth;
  const targetBottom = target.top + areaHeight;
  const spanLeft = Math.min(source.left, target.left);
  const spanRight = Math.max(source.right, targetRight);
  const spanTop = Math.min(source.top, target.top);
  const spanBottom = Math.max(source.bottom, targetBottom);

  // Cutting lines only span the columns/rows covered by the two
  // rectangles, so cells outside the segments are never split.
  const hBounds = buildBoundLines(
    [source.top, source.bottom, target.top, targetBottom].map((coord) => ({
      coord,
      from: spanLeft,
      to: spanRight,
    })),
    height,
  );
  const vBounds = buildBoundLines(
    [source.left, source.right, target.left, targetRight].map((coord) => ({
      coord,
      from: spanTop,
      to: spanBottom,
    })),
    width,
  );

  const fragments = fragmentTable(table, map, hBounds, vBounds);

  const colWidths: number[] = [];
  for (let col = 0; col < width; col++) {
    colWidths.push(effectiveColWidth(table, map, col));
  }

  const dest = new Map<
    number,
    { fragment: CellFragment; col: number; row: number }
  >();
  // Every grid slot covered by a placed fragment. Anchor slots are also
  // keys of `dest`; continuation slots only appear here so that the
  // row builder can skip them instead of emitting extra cells.
  const covered = new Set<number>();
  const place = (fragment: CellFragment, col: number, row: number) => {
    dest.set(row * width + col, { fragment, col, row });
    const spanW = fragment.rect.right - fragment.rect.left;
    const spanH = fragment.rect.bottom - fragment.rect.top;
    for (let r = 0; r < spanH; r++) {
      for (let c = 0; c < spanW; c++) {
        covered.add((row + r) * width + col + c);
      }
    }
  };
  for (const fragment of fragments) {
    const { rect } = fragment;
    if (inRect(source, rect.left, rect.top)) {
      // Every source fragment moves with its shape intact; fragments
      // without the original top-left grid point simply carry no
      // content. Skipping them would wrongly split the target area.
      place(
        fragment,
        rect.left - source.left + target.left,
        rect.top - source.top + target.top,
      );
    } else if (!inRect(target, rect.left, rect.top)) {
      place(fragment, rect.left, rect.top);
    }
  }

  // Column widths belong to the logical columns of the original grid;
  // every result cell takes the widths of the columns it ends on.
  const widthFor = (left: number, span: number): number[] | null => {
    const result: number[] = [];
    let anyWidth = false;
    for (let col = left; col < left + span; col++) {
      const value = colWidths[col] || 0;
      if (value) anyWidth = true;
      result.push(value);
    }
    return anyWidth ? result : null;
  };

  const cellAttrs = (
    base: CellAttrs | undefined,
    rect: Rect,
  ): CellAttrs => ({
    ...(base || {}),
    colspan: rect.right - rect.left,
    rowspan: rect.bottom - rect.top,
    colwidth: widthFor(rect.left, rect.right - rect.left),
  });

  const rows: Node[] = [];
  for (let row = 0; row < height; row++) {
    const rowNode = table.child(row);
    const cells: Node[] = [];
    for (let col = 0; col < width; col++) {
      const key = row * width + col;
      const entry = dest.get(key);
      if (entry) {
        const { fragment, col: destCol, row: destRow } = entry;
        // The span keeps the fragment's size but its width follows the
        // logical columns it ends up covering, not its origin columns.
        const spanRect: Rect = {
          left: destCol,
          top: destRow,
          right: destCol + fragment.rect.right - fragment.rect.left,
          bottom: destRow + fragment.rect.bottom - fragment.rect.top,
        };
        const attrs = cellAttrs(fragment.attrs, spanRect);
        cells.push(
          fragment.hasContent
            ? fragment.type.createChecked(
                attrs,
                fragment.content,
                fragment.marks,
              )
            : fragment.type.createAndFill(attrs, undefined, fragment.marks)!,
        );
      } else if (covered.has(key)) {
        // Continuation slot of a colspan/rowspan fragment placed above.
        continue;
      } else {
        // A slot emptied by the source area. The single replacement
        // cell inherits the type and custom attributes of the cell
        // originally at this position, with its span reset to one.
        const original = table.nodeAt(map.map[key])!;
        const attrs = cellAttrs(original.attrs as CellAttrs, {
          left: col,
          top: row,
          right: col + 1,
          bottom: row + 1,
        });
        cells.push(
          original.type.createAndFill(attrs, undefined, original.marks)!,
        );
      }
    }
    rows.push(rowNode.type.createChecked(rowNode.attrs, cells, rowNode.marks));
  }

  return table.type.createChecked(table.attrs, rows, table.marks);
}

// Validate the parameters against the given document position. Returns
// the table node and its start position when the move is applicable.
export function validateCellAreaMove(
  doc: Node,
  tablePos: number,
  source: Rect,
  target: { left: number; top: number },
): { table: Node; tableStart: number } | null {
  if (
    !isInt(tablePos) ||
    tablePos < 0 ||
    !source ||
    !target ||
    !isInt(source.left) ||
    !isInt(source.top) ||
    !isInt(source.right) ||
    !isInt(source.bottom) ||
    !isInt(target.left) ||
    !isInt(target.top)
  ) {
    return null;
  }
  if (
    source.left < 0 ||
    source.top < 0 ||
    source.right <= source.left ||
    source.bottom <= source.top ||
    tablePos > doc.content.size
  ) {
    return null;
  }
  const table = doc.nodeAt(tablePos);
  if (!table || table.type.spec.tableRole != 'table') return null;
  const map = TableMap.get(table);
  if (map.problems) return null;
  const width = map.width;
  const height = map.height;
  const areaWidth = source.right - source.left;
  const areaHeight = source.bottom - source.top;
  if (
    source.right > width ||
    source.bottom > height ||
    target.left < 0 ||
    target.top < 0 ||
    target.left + areaWidth > width ||
    target.top + areaHeight > height
  ) {
    return null;
  }
  if (target.left == source.left && target.top == source.top) return null;
  return { table, tableStart: tablePos + 1 };
}
