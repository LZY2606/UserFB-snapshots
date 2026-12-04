// vtree.js — pure virtualized-tree geometry and selection logic.
// No DOM access here so the same functions run in Node tests and in the
// browser. No third-party tree component is used anywhere.

// flatten turns the hierarchy into the visible ordered row list, honouring the
// expanded set. Rows are {id, depth}.
export function flatten(nodes, roots, expanded) {
  const rows = [];
  const walk = (id, depth) => {
    rows.push({ id, depth });
    const n = nodes.get(id);
    if (n && n.hasChildren && expanded.has(id)) {
      for (const child of (n.children || [])) walk(child, depth + 1);
    }
  };
  for (const id of roots) walk(id, 0);
  return rows;
}

// visibleRange computes the windowed row range for a viewport.
export function visibleRange(rowCount, scrollTop, viewportHeight, rowHeight, overscan = 4) {
  const start = Math.max(0, Math.floor(scrollTop / rowHeight) - overscan);
  const visible = Math.ceil(viewportHeight / rowHeight) + overscan * 2;
  const end = Math.min(rowCount, start + visible);
  return { start, end };
}

// indexById maps a flattened row list to row indices.
export function indexById(rows) {
  const m = new Map();
  rows.forEach((r, i) => m.set(r.id, i));
  return m;
}

// rangeBetween returns every visible id from anchor to focus inclusive, in
// visible order. Used for Shift+click and Shift+Arrow range selection.
export function rangeBetween(rows, anchorId, focusId) {
  const idx = indexById(rows);
  const a = idx.get(anchorId);
  const b = idx.get(focusId);
  if (a === undefined || b === undefined) return [];
  const lo = Math.min(a, b);
  const hi = Math.max(a, b);
  return rows.slice(lo, hi + 1).map((r) => r.id);
}

// nextVisible / prevVisible implement keyboard focus movement.
export function nextVisible(rows, id) {
  const idx = indexById(rows);
  const i = idx.get(id);
  if (i === undefined || i + 1 >= rows.length) return id;
  return rows[i + 1].id;
}

export function prevVisible(rows, id) {
  const idx = indexById(rows);
  const i = idx.get(id);
  if (i === undefined || i <= 0) return id;
  return rows[i - 1].id;
}

// parentOf returns the visible parent id (or null when the row is a root).
export function parentOf(nodes, id) {
  const n = nodes.get(id);
  return n && n.parentId ? n.parentId : null;
}
