// Pure UI model for the simulator. Imported by the browser page and by
// test/checks.mjs, so the checks exercise the same logic the page renders.
// This module touches no DOM and performs no I/O.

export const PAGE_STATUS = Object.freeze({
  idle: 'idle',
  loading: 'loading',
  failed: 'failed',
  cancelled: 'cancelled',
  completed: 'completed',
});

export const STATUS_LABEL = Object.freeze({
  idle: '空闲',
  loading: '下载中',
  failed: '已断开',
  cancelled: '已取消',
  completed: '已完成',
});

export function statusLabel(status) {
  return STATUS_LABEL[status] ?? `未知(${String(status)})`;
}

// UTF-8 byte length. The server is authoritative for delivered bytes; this
// helper lets the UI cross-check the screenshot content it renders.
export function utf8Bytes(text) {
  if (typeof TextEncoder !== 'undefined') return new TextEncoder().encode(text).length;
  return Buffer.byteLength(text, 'utf8'); // Node fallback for tests
}

// pageModel turns a session's page state into exactly what must be displayed.
// receivedBytes is never synthesized from a percentage: it is the server's
// count of bytes in applied chunks.
export function pageModel(page) {
  const chunks = (page.chunks ?? []).map((c) => ({
    time: c.time,
    seq: c.seq,
    text: c.text,
    bytes: c.bytes,
  }));
  return {
    requestId: page.requestId ?? '',
    status: page.status ?? PAGE_STATUS.idle,
    statusLabel: statusLabel(page.status),
    received: page.received ?? '',
    receivedBytes: Number(page.receivedBytes ?? 0),
    bytesLabel: `已确认字节：${Number(page.receivedBytes ?? 0)} B`,
    headers: (page.headers ?? []).map((h) => ({ name: h.name, value: h.value })),
    chunks,
    error: page.error ?? '',
    empty: chunks.length === 0,
  };
}

// queueModel renders only already-scheduled events, in (time, seq) order.
export function queueModel(pending) {
  return (pending ?? []).map((ev, i) => ({
    index: i + 1,
    time: ev.time,
    seq: ev.seq,
    kind: ev.kind,
    request: ev.request ?? '',
    data: ev.data ?? '',
    reason: ev.reason ?? '',
    status: ev.status ?? 0,
    headers: ev.headers ?? [],
  }));
}

// snapshotSequence renders the UI-state sequence captured after each advance.
// Replay must reproduce it byte-for-byte; compare() is used by both the page
// and the checks.
export function snapshotSequence(snapshots) {
  return (snapshots ?? []).map((snap, i) => ({
    index: i + 1,
    clock: snap.clock,
    requestId: snap.page?.requestId ?? '',
    status: snap.page?.status ?? PAGE_STATUS.idle,
    statusLabel: statusLabel(snap.page?.status),
    receivedBytes: Number(snap.page?.receivedBytes ?? 0),
    received: snap.page?.received ?? '',
    ignoredLateCompletions: Number(snap.page?.ignoredLateCompletions ?? 0),
  }));
}

export function snapshotSequenceKey(state) {
  return JSON.stringify(snapshotSequence(state.snapshots));
}

// CompletionNotifications models the page's pending "download complete" UI
// notification. A notification is keyed by request id; switching the current
// request id immediately makes any notification for the previous id invalid.
export class CompletionNotifications {
  constructor() {
    this.requestId = null;
    this.pending = null;
    this.delivered = 0;
    this.invalidated = 0;
    this.last = null;
    this.lastSeenSeq = -1;
  }

  // setRequest is called on every render with the page's current request id.
  setRequest(requestId) {
    if (this.requestId === requestId) return;
    if (this.pending && this.pending.requestId !== requestId) {
      this.invalidated += 1;
      this.pending = null;
    }
    this.requestId = requestId;
  }

  // notifyComplete queues a UI completion notice. Returns false (and counts it
  // as invalidated) when the id is already stale.
  notifyComplete(requestId, time) {
    if (requestId !== this.requestId) {
      this.invalidated += 1;
      return false;
    }
    this.pending = { requestId, time };
    return true;
  }

  // take delivers the queued notice, or null if there is none or it went
  // stale before delivery.
  take() {
    if (!this.pending) return null;
    if (this.pending.requestId !== this.requestId) {
      this.invalidated += 1;
      this.pending = null;
      return null;
    }
    const note = this.pending;
    this.pending = null;
    this.delivered += 1;
    this.last = note;
    return note;
  }

  stats() {
    return { delivered: this.delivered, invalidated: this.invalidated, pending: this.pending };
  }
}

// deriveCompletion applies one render pass: it syncs the tracker to the page's
// current request id and queues a notice only for a complete event that
// actually applied to that current request. It records the last applied seq it
// has seen so the same event is never notified twice across re-renders.
export function deriveCompletion(state, tracker) {
  tracker.setRequest(state.page?.requestId ?? '');
  const executed = state.executed ?? [];
  let notice = null;
  for (const ev of executed) {
    if (ev.seq <= tracker.lastSeenSeq) continue;
    tracker.lastSeenSeq = ev.seq;
    if (
      ev.applied &&
      ev.kind === 'complete' &&
      ev.request === tracker.requestId &&
      state.page?.status === PAGE_STATUS.completed
    ) {
      tracker.notifyComplete(ev.request, ev.time);
    }
  }
  notice = tracker.take();
  return notice ? { ...notice, handled: true } : null;
}

// replayReport compares two state objects (or two snapshot arrays) and reports
// whether the replay reproduced them exactly, plus the first divergence.
export function replayReport(before, after) {
  const leftSnaps = Array.isArray(before) ? before : before?.snapshots;
  const rightSnaps = Array.isArray(after) ? after : after?.snapshots;
  if (snapshotSequenceKey({ snapshots: leftSnaps }) === snapshotSequenceKey({ snapshots: rightSnaps })) {
    return { equal: true, count: snapshotSequence(leftSnaps).length, index: -1 };
  }
  const left = snapshotSequence(leftSnaps);
  const right = snapshotSequence(rightSnaps);
  const n = Math.max(left.length, right.length);
  for (let i = 0; i < n; i++) {
    if (JSON.stringify(left[i]) !== JSON.stringify(right[i])) {
      return { equal: false, count: n, index: i + 1, before: left[i], after: right[i] };
    }
  }
  return { equal: false, count: n, index: n };
}

// canAdvance encodes the pause rule: while the panel is paused no advance
// action may be sent, so the virtual clock cannot move.
export function canAdvance(paused) {
  return !paused;
}

// nextEventTime picks the next due event, or the given fallback when the
// queue is empty (still an explicit user action, never automatic).
export function nextEventTime(pending, fallback) {
  if (!pending || pending.length === 0) return fallback;
  return pending[0].time;
}
