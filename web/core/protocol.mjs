// protocol.mjs — wire envelopes shared by the browser faces and test/checks.mjs.
//
// The Go bridge is transport-only; all menu semantics live in these modules so
// the exact same implementation runs in the browser and in Node checks.

export const PROTOCOL = 'menu-bridge/1';

export const LANE = { DOWN: 'down', UP: 'up' };

export const PACKET = {
  SNAPSHOT: 'snapshot', // full tree, always safe to apply
  DELTA: 'delta',       // incremental structure ops, carries base/next versions
  AVAILABILITY: 'availability', // enabled-state patch, never changes structure
  CLICK: 'click',       // menu -> document activation
  SNAPSHOT_REQUEST: 'snapshot-request', // mirror -> document, ask for full tree
  CLICK_RESULT: 'click-result',
};

// Rejection codes used by MenuMirror and Workspace dispatch.
export const REJECT = {
  BASE_MISMATCH: 'BASE_MISMATCH',        // delta.base !== receiver.version (gap or stale)
  DOC_MISMATCH: 'DOC_MISMATCH',          // packet belongs to another document
  EPOCH_MISMATCH: 'EPOCH_MISMATCH',      // packet binding epoch is stale
  RADIO_INVARIANT: 'RADIO_INVARIANT_VIOLATION',
  UNKNOWN_KIND: 'UNKNOWN_KIND',
  STALE_DOCUMENT: 'STALE_DOCUMENT',      // click targets a non-active document
  STALE_BINDING_EPOCH: 'STALE_BINDING_EPOCH',
  ACTION_NOT_FOUND: 'ACTION_NOT_FOUND',  // stable action id absent in current doc
  ACTION_DISABLED: 'ACTION_DISABLED',    // document current state says disabled
  NO_ACTIVE_DOCUMENT: 'NO_ACTIVE_DOCUMENT',
  MENU_CLOSED: 'MENU_CLOSED',
  BAD_PACKET: 'BAD_PACKET',
};

let counter = 0;
export function uid(prefix = 'id') {
  counter = (counter + 1) % 1e9;
  return `${prefix}_${Date.now().toString(36)}_${counter.toString(36)}${Math.random().toString(36).slice(2, 7)}`;
}

// Deep clone for plain JSON data (menu items / document state).
export function clone(value) {
  return JSON.parse(JSON.stringify(value));
}

export function makeSnapshot({ docId, bindingEpoch, version, items, note }) {
  return {
    protocol: PROTOCOL,
    id: uid('snap'),
    kind: PACKET.SNAPSHOT,
    docId,
    bindingEpoch: bindingEpoch ?? 0,
    version,
    items: clone(items),
    note: note ?? null,
    createdAt: Date.now(),
  };
}

export function makeDelta({ docId, bindingEpoch, base, next, ops, note }) {
  if (!Array.isArray(ops)) throw new Error('delta requires an ops array');
  return {
    protocol: PROTOCOL,
    id: uid('delta'),
    kind: PACKET.DELTA,
    docId,
    bindingEpoch: bindingEpoch ?? 0,
    base,
    next,
    ops: clone(ops),
    note: note ?? null,
    createdAt: Date.now(),
  };
}

export function makeAvailability({ docId, bindingEpoch, seq, changes, note }) {
  return {
    protocol: PROTOCOL,
    id: uid('avail'),
    kind: PACKET.AVAILABILITY,
    docId,
    bindingEpoch: bindingEpoch ?? 0,
    seq: seq ?? Date.now(),
    changes: clone(changes), // [{id, enabled}]
    note: note ?? null,
    createdAt: Date.now(),
  };
}

// A click binds the *stable action id captured from the rendered row*, plus the
// menu session and the document binding it was opened against. rowIndex is
// diagnostic only — it must never be used for dispatch.
export function makeClick({ docId, bindingEpoch, menuSessionId, frozenVersion, actionId, rowIndex, label }) {
  if (!actionId) throw new Error('click requires stable actionId');
  return {
    protocol: PROTOCOL,
    id: uid('click'),
    kind: PACKET.CLICK,
    docId,
    bindingEpoch: bindingEpoch ?? 0,
    menuSessionId: menuSessionId ?? null,
    frozenVersion: frozenVersion ?? null,
    actionId,
    rowIndex: Number.isInteger(rowIndex) ? rowIndex : null,
    label: label ?? null,
    createdAt: Date.now(),
  };
}

export function makeSnapshotRequest({ docId, bindingEpoch, haveVersion, reason, detail }) {
  return {
    protocol: PROTOCOL,
    id: uid('snapreq'),
    kind: PACKET.SNAPSHOT_REQUEST,
    docId: docId ?? null,
    bindingEpoch: bindingEpoch ?? 0,
    haveVersion,
    reason,
    detail: detail ?? null,
    createdAt: Date.now(),
  };
}

export function makeClickResult({ clickId, ok, code, message, actionId, docId, extra }) {
  return {
    protocol: PROTOCOL,
    id: uid('result'),
    kind: PACKET.CLICK_RESULT,
    clickId: clickId ?? null,
    docId: docId ?? null,
    actionId: actionId ?? null,
    ok: !!ok,
    code: ok ? 'OK' : code || 'REJECTED',
    message: message || '',
    extra: extra ?? null,
    createdAt: Date.now(),
  };
}

export function sleep(ms) {
  return new Promise((resolve) => setTimeout(resolve, ms));
}
