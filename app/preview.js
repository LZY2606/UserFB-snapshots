// Incremental preview for the copy editor.
//
// Every translation still runs through the instance's own production path
// (i18n.t -> Translator.translate -> resolve -> Interpolator). We only install
// transparent observers around one translator instance for the synchronous
// duration of a single row parse:
//
//   * translate  -> a frame per t() call; the frame stack mirrors the nesting
//                   relationship, so repeated $t() occurrences become sibling
//                   nodes in appearance order;
//   * resolve    -> the source fields of the candidate that actually won
//                   (usedLng / usedNS / exactUsedKey);
//   * getResource -> every candidate the resolver read, including the missing
//                    candidates tried before the final hit. The set of these
//                    (lng, ns, exactKey) tuples is the row's dependency set.
//
// An edit only re-runs the rows whose last parse read the exact resource that
// was written. Rows that are not re-run keep their snapshot object identity.
// All observation state lives in the closures of one createPreview call and is
// only active during that call's synchronous parse; plain t()/returnDetails
// calls pass through untouched, and other i18n instances have their own
// translator and are never wrapped.

const DEP_SEPARATOR = '\u0000';

const dependencyKey = (lng, ns, key) => `${lng}${DEP_SEPARATOR}${ns}${DEP_SEPARATOR}${key}`;

// The trace exposes the count the branch was selected with; i18next only runs
// plural handling for numeric/bigint counts (string counts are plain keys).
const traceCount = (count) => {
  if (typeof count === 'number') return Number.isFinite(count) ? count : null;
  if (typeof count === 'bigint') return Number(count);
  return null;
};

// A resolve result is a real resource hit only when the resolver's own
// validity rule accepts it (returnNull/returnEmptyString default to false).
const resolvedHit = (translator, resolved) =>
  !!resolved && resolved.res !== undefined && translator.isValidLookup(resolved.res);

const toTraceNode = (frame, translator) => {
  const resolved = frame.resolved;
  const hit = resolvedHit(translator, resolved);
  return {
    key: frame.key,
    count: frame.count,
    usedLng: hit ? (resolved.usedLng ?? null) : null,
    usedNS: hit ? (resolved.usedNS ?? null) : null,
    exactUsedKey: hit ? (resolved.exactUsedKey ?? null) : null,
    text: frame.text,
    children: frame.children.map((child) => toTraceNode(child, translator)),
  };
};

export function createPreview(i18n, rows) {
  const translator = i18n && i18n.translator;
  if (!translator || typeof translator.translate !== 'function') {
    throw new Error('createPreview(i18n, rows): i18n instance with an initialized translator is required');
  }

  const rowList = Array.isArray(rows) ? rows : [];

  // The session of the row currently being parsed, or null between parses.
  // Because the production path is fully synchronous with inline resources,
  // at most one session is active at a time.
  let activeSession = null;

  // Capture the current methods so wrappers chain correctly when several
  // previews (or other observers) are installed on the same instance.
  const original = {
    translate: translator.translate,
    resolve: translator.resolve,
    getResource: translator.getResource,
  };

  translator.translate = function observedTranslate(...args) {
    const session = activeSession;
    if (!session) return original.translate.apply(this, args);

    const rawKey = args[0];
    const options = args[1] && typeof args[1] === 'object' ? args[1] : {};
    const key = Array.isArray(rawKey) ? String(rawKey[rawKey.length - 1]) : String(rawKey);

    const frame = {
      key,
      count: traceCount(options.count),
      resolved: null,
      children: [],
      text: '',
    };
    const parent = session.stack[session.stack.length - 1];
    if (parent) parent.children.push(frame);
    else session.roots.push(frame);
    session.stack.push(frame);

    let result;
    try {
      result = original.translate.apply(this, args);
    } finally {
      session.stack.pop();
    }

    // A normal t() call returns the fully interpolated/nested string; the
    // returnDetails shape is never used by preview parses.
    frame.text =
      typeof result === 'string'
        ? result
        : result && typeof result.res === 'string'
          ? result.res
          : String(result ?? '');
    return result;
  };

  translator.resolve = function observedResolve(...args) {
    const resolved = original.resolve.apply(this, args);
    const session = activeSession;
    if (session) {
      const frame = session.stack[session.stack.length - 1];
      if (frame) frame.resolved = resolved;
    }
    return resolved;
  };

  translator.getResource = function observedGetResource(lng, ns, key, ...rest) {
    const session = activeSession;
    if (session) {
      // Every actual store read is a candidate the resolution depended on,
      // misses included. Recorded per row (not per frame) for invalidation.
      session.dependencies.add(dependencyKey(lng, ns, key));
    }
    return original.getResource.call(this, lng, ns, key, ...rest);
  };

  // One stable snapshot object per row until that row is recomputed.
  const snapshots = new Array(rowList.length);
  // The candidate set read during each row's most recent parse.
  const dependencies = rowList.map(() => new Set());

  const recomputeRow = (index) => {
    const row = rowList[index];
    const session = { stack: [], roots: [], dependencies: new Set() };
    activeSession = session;
    let text;
    try {
      // The single production entry point: plural selection, interpolation,
      // escaping, nesting, defaults, lng/fallback and fallbackNS all happen
      // inside i18next exactly as for an ordinary t() call.
      text = i18n.t(row.key, row.options || {});
    } finally {
      activeSession = null;
    }

    const rootFrame = session.roots[0];
    const trace = rootFrame ? toTraceNode(rootFrame, translator) : null;
    const snapshotRow = { id: row.id, text, trace };
    snapshots[index] = snapshotRow;
    dependencies[index] = session.dependencies;
    return snapshotRow;
  };

  // Initial parse of every row (the only pass that translates all rows).
  for (let i = 0; i < rowList.length; i += 1) recomputeRow(i);

  const snapshot = () => snapshots.slice();

  const edit = (change) => {
    const { lng, ns, key, value } = change || {};
    // Add or replace one flat string resource through the instance's store.
    i18n.addResource(lng, ns, key, value);

    const written = dependencyKey(lng, ns, key);
    const changed = [];

    // Rows are visited in original order; only rows whose last parse read
    // the written candidate are re-executed.
    for (let i = 0; i < rowList.length; i += 1) {
      if (dependencies[i].has(written)) {
        recomputeRow(i);
        changed.push(rowList[i].id);
      }
    }

    return { changed, snapshot: snapshots.slice() };
  };

  return { snapshot, edit };
}

export default createPreview;

// --- Legacy full-rebuild helpers (kept for task_support/baseline.mjs) ------
// The incremental API above is the supported editor path; these preserve the
// original every-row rebuild behaviour used by the baseline script.
export function renderRows(i18n, rows) {
  return rows.map(({ id, key, options }) => ({
    id,
    text: i18n.t(key, options),
    details: i18n.t(key, { ...options, returnDetails: true, nest: false }),
  }));
}

export function editResource(i18n, rows, edit) {
  i18n.addResource(edit.lng, edit.ns, edit.key, edit.value);
  return renderRows(i18n, rows);
}
