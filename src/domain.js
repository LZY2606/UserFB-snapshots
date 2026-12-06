// Pure domain logic for the notification center. No I/O, no timers:
// every method takes an explicit `now` (ms since epoch) so time can be
// advanced deterministically by tests and by the control panel.
//
// Storage shape (all ids are strings):
//   groups:  { id, docId, reasonId, members: eventId[], lastAt, version }
//            `version` changes whenever the set of members changes, so a
//            client that saw [e1,e2] can act on exactly those and no
//            later arrivals.
//   events:  { id, groupId, docId, reasonId, kind, persistent, toast,
//              title, detail, source, createdAt, expiresAt, version,
//              read, cleared, toastClosed, receipt (action result) }

const AGGREGATION_WINDOW_MS = 30_000;
const DEFAULT_TTL_MS = 5 * 60_000;
const MAX_LAT_REPLAY = 500;

let __groupSeq = 0;
let __eventSeq = 0;
let __batchSeq = 0;

export function resetStateForTests() {
  __groupSeq = 0;
  __eventSeq = 0;
  __batchSeq = 0;
}

export class Ledger {
  constructor(now = 0) {
    this.now = now;
    this.groups = new Map();
    this.events = new Map();
    this.receipts = new Map();      // actionId -> receipt
    this.receiptOrder = [];         // actionId, insertion order
    this.latQueue = [];             // late events waiting for release
    this.timeline = [];             // every event ever ingested
    this.actionCounts = {};         // actionId -> {executed, replays, blocked}
    this.lateReleased = 0;
    this.droppedForMemory = 0;
  }

  tick(now) {
    if (Number.isFinite(now)) this.now = now;
    return this.now;
  }

  _nextGroupId() { return 'g' + (++__groupSeq); }
  _nextEventId() { return 'ev' + (++__eventSeq); }

  _isExpired(ev, now) { return ev.expiresAt !== null && ev.expiresAt <= now; }

  // ---- ingestion ----------------------------------------------------------

  // Register an incoming event.
  //
  // An event always has an identity. Two orthogonal surfaces:
  //   persistent  -> appears in the inbox, can be read/cleared/acted on
  //   toast       -> appears as a transient banner until closed
  // A single event can have both surfaces (e.g. e1), which is exactly the
  // "closing the toast is not the same as reading the notification" case.
  // A toast that arrives late (or with persistent:false) never enters an
  // inbox group.
  ingest(spec, {late = false} = {}) {
    const now = spec.now ?? this.now;
    const createdAt = spec.createdAt ?? now;
    const kind = spec.kind === 'toast' ? 'toast' : 'persistent';
    const persistent = spec.persistent === undefined ? kind !== 'toast' : !!spec.persistent;
    const toast = spec.toast === undefined ? (kind === 'toast' || !persistent) : !!spec.toast;
    const event = {
      id: spec.id ?? this._nextEventId(),
      groupId: null,
      docId: spec.docId ?? 'doc-main',
      reasonId: spec.reasonId ?? 'reason-default',
      kind,
      persistent,
      toast,
      title: String(spec.title ?? spec.reasonId ?? 'notification'),
      detail: String(spec.detail ?? ''),
      source: String(spec.source ?? 'bundled-script'),
      createdAt,
      expiresAt: spec.expiresAt === undefined ? createdAt + DEFAULT_TTL_MS : spec.expiresAt,
      version: 0,
      read: false,
      cleared: null,
      toastClosed: false,
      receipt: null,
      lateQueued: false
    };

    // Same identity delivered again is a revision of that event, not a new
    // member: the aggregate keeps one slot, the event's own version moves
    // forward, so a UI holding the old version is refused until it refreshes.
    // A late revision is simply dropped -- the ledger already has a newer
    // state of that identity.
    const existing = this.events.get(event.id);
    if (existing) {
      if (late) return {revised: false, dropped: 'late-revision', eventId: existing.id};
      Object.assign(existing, {
        title: event.title,
        detail: event.detail,
        source: event.source,
        createdAt: event.createdAt,
        expiresAt: event.expiresAt
      });
      existing.version++;
      return {revised: true, eventId: existing.id, version: existing.version, groupId: existing.groupId};
    }

    // A late delivery is held in the release queue even if still valid:
    // the control panel decides when it enters the ledger. An event that
    // arrives already past its expiry is gated the same way -- when it is
    // released it can only appear as history, never as an actionable
    // member (the action check re-tests expiry). A late revision of an
    // identity the ledger already holds is queued too; release discards it
    // in favour of the newer in-ledger state.
    if (late || this._isExpired(event, now)) {
      event.lateQueued = true;
      this.latQueue.push(event);
      if (this.latQueue.length > MAX_LAT_REPLAY) {
        this.latQueue.splice(0, this.latQueue.length - MAX_LAT_REPLAY);
        this.droppedForMemory++;
      }
      return {queued: true, eventId: event.id, groupId: null, late: true};
    }

    this._attach(event);
    return {queued: false, eventId: event.id, groupId: event.groupId, late: false};
  }

  // Release everything the transport delivered late. Validity is not a
  // reason to hide it: expired members land in history with a note, but
  // the per-action guard keeps them inert.
  releaseLate(now = this.now) {
    const pending = this.latQueue.splice(0);
    let released = 0, releasedExpired = 0, releasedRevisions = 0;
    for (const ev of pending) {
      ev.lateQueued = false;
      if (this.events.has(ev.id)) {
        // A revision of an identity we already hold. The newer ledger state
        // wins; the queued copy is discarded rather than overwriting it.
        releasedRevisions++;
        continue;
      }
      const expiredNow = this._isExpired(ev, now);
      this._attach(ev);
      this.lateReleased++;
      released++;
      if (expiredNow) releasedExpired++;
    }
    return {released, releasedExpired, releasedRevisions};
  }

  // Local re-delivery hint: take one specific queued id out of the release
  // queue and attach it now. Still respects the expiry guard on action.
  releaseLateOne(eventId, now = this.now) {
    const idx = this.latQueue.findIndex(ev => ev.id === eventId);
    if (idx === -1) return {released: false, reason: 'not-queued'};
    const [ev] = this.latQueue.splice(idx, 1);
    ev.lateQueued = false;
    if (this.events.has(ev.id)) return {released: false, reason: 'stale-revision'};
    const expiredNow = this._isExpired(ev, now);
    this._attach(ev);
    this.lateReleased++;
    return {released: true, expiredNow, eventId};
  }

  _attach(event) {
    const group = this._findAggregateGroup(event);
    if (!group) {
      const fresh = {
        id: this._nextGroupId(),
        docId: event.docId,
        reasonId: event.reasonId,
        members: [],
        lastAt: event.createdAt,
        version: 1
      };
      event.groupId = fresh.id;
      event.version = 1;
      fresh.members.push(event.id);
      this.groups.set(fresh.id, fresh);
      this.events.set(event.id, event);
      this.timeline.push(event.id);
      return;
    }
    event.groupId = group.id;
    group.members.push(event.id);
    group.lastAt = Math.max(group.lastAt, event.createdAt);
    group.version++;
    event.version = group.version;
    this.events.set(event.id, event);
    this.timeline.push(event.id);
  }

  _findAggregateGroup(event) {
    let best = null;
    for (const g of this.groups.values()) {
      if (g.docId !== event.docId || g.reasonId !== event.reasonId) continue;
      if (Math.abs(event.createdAt - g.lastAt) > AGGREGATION_WINDOW_MS) continue;
      if (!best || g.lastAt > best.lastAt) best = g;
    }
    return best;
  }

  // ---- read / clear / close ----------------------------------------------

  // Mark `eventIds` read. There is deliberately no "all" here: the chrome can
  // only act on fingerprints it captured when the click happened. Only
  // persistent members can be read; a toast-only event has no inbox state.
  seenRead(eventIds, _version, {source: _source} = {}) {
    let changed = 0;
    for (const id of asSet(eventIds)) {
      const ev = this.events.get(id);
      if (!ev || !ev.persistent) continue;
      if (!ev.read) { ev.read = true; changed++; }
    }
    return {changed, readAt: this.now};
  }

  // Mark `eventIds` cleared at `now`; remembered so restore can bring back
  // exactly these members if they are still valid. Each call gets a unique
  // batch sequence so two clears in the same millisecond stay distinguishable
  // when an undo later asks "was this member cleared by that batch?".
  clear(eventIds, _version, now = this.now) {
    let changed = 0;
    const batch = {seq: ++__batchSeq, clearedAt: now};
    for (const id of asSet(eventIds)) {
      const ev = this.events.get(id);
      if (!ev || !ev.persistent || ev.cleared !== null) continue;
      ev.cleared = batch;
      changed++;
    }
    return {changed, clearedAt: now, batchSeq: batch.seq};
  }

  // Undo a specific clear batch: only the exact members cleared by that
  // batch (and still unexpired at `now`) come back.
  restoreClear(batch, now = this.now) {
    if (!batch || !Array.isArray(batch.eventIds) ||
        !Number.isFinite(batch.clearedAt) || !Number.isFinite(batch.batchSeq)) {
      throw new Error('bad restored batch');
    }
    let restored = 0;
    let skippedExpired = 0;
    for (const id of batch.eventIds) {
      const ev = this.events.get(id);
      if (!ev || !ev.cleared || ev.cleared.seq !== batch.batchSeq) continue;
      if (this._isExpired(ev, now)) { skippedExpired++; continue; }
      ev.cleared = null;
      restored++;
    }
    return {restored, skippedExpired};
  }

  // Short toast dismissal: per-event, never touches `read`. A toast that
  // shares an identity with a persistent notification (persistent:true,
  // toast:true) keeps the persistent member's unread state untouched.
  closeToast(eventId) {
    const ev = this.events.get(eventId);
    if (!ev) throw new Error('unknown event ' + eventId);
    if (!ev.toast) throw new Error('event is not a toast: ' + eventId);
    ev.toastClosed = true;
    return {closed: true, read: ev.read, persistent: ev.persistent};
  }

  // ---- actions ------------------------------------------------------------

  // All state transitions of an action are guarded by one check performed
  // synchronously against `this.now`: version must match what the UI saw
  // and the event must still be live.
  _resolveAction(actionId, eventId, version, now) {
    const ev = this.events.get(eventId);
    if (!ev) return {blocked: 'unknown-event'};
    if (!ev.persistent) return {blocked: 'not-actionable'};
    if (ev.receipt) {
      // A receipt exists for this member. The retry of the SAME request
      // (same actionId and version) gets the stored receipt and no second
      // effect. A different request against an already-resolved member is
      // blocked rather than silently mapped onto the old receipt.
      if (actionId === ev.receipt.actionId && version === ev.receipt.version) {
        return {receipt: ev.receipt, replay: true};
      }
      return {blocked: 'already-resolved'};
    }
    if (version !== ev.version) return {blocked: 'stale-version'};
    // A cleared member is no longer on screen; an stale UI must restore it
    // before acting again.
    if (ev.cleared !== null) return {blocked: 'cleared'};
    if (this._isExpired(ev, now)) return {blocked: 'expired'};
    return {execute: true, ev};
  }

  _recordAction(actionId, result) {
    const c = (this.actionCounts[actionId] ??= {executed: 0, replays: 0, blocked: 0});
    if (result.blocked) c.blocked++;
    else if (result.replay) c.replays++;
    else c.executed++;
  }

  // `simulateLostReply` models the confirmation reply being lost in
  // transit: the effect happens, the server stores the receipt, but the
  // caller sees an error. A retry with the same actionId+version finds the
  // same receipt and does not execute again.
  performAction({actionId, eventId, version, payload, simulateLostReply = false}, now = this.now) {
    const res = this._resolveAction(actionId, eventId, version, now);

    if (res.receipt) {
      // Exactly-once: replay of a request whose receipt the server holds.
      this._recordAction(actionId, {replay: true});
      if (!simulateLostReply) this._touchReceipt(actionId);
      return {receipt: res.receipt, replay: true};
    }
    if (res.blocked) {
      this._recordAction(actionId, {blocked: res.blocked});
      return {blocked: res.blocked};
    }

    const ev = res.ev;
    const receipt = {
      actionId,
      eventId,
      version,
      executedAt: now,
      payload: payload ?? null,
      status: 'confirmed'
    };
    ev.receipt = receipt;
    this._storeReceipt(receipt);
    this._recordAction(actionId, {executed: true});

    if (simulateLostReply) {
      return {earlier: {receipt: receipt}, simulateLostReply: true, lost: true};
    }
    return {receipt: receipt, executed: true};
  }

  _storeReceipt(receipt) {
    this.receipts.set(receipt.actionId, receipt);
    this.receiptOrder.push(receipt.actionId);
    if (this.receiptOrder.length > 1000) {
      const drop = this.receiptOrder.shift();
      this.receipts.delete(drop);
    }
  }

  _touchReceipt(actionId) {
    const idx = this.receiptOrder.indexOf(actionId);
    if (idx !== -1) {
      this.receiptOrder.splice(idx, 1);
      this.receiptOrder.push(actionId);
    }
  }

  // Return the receipt only; an unknown actionId is an error, not a new
  // execution.
  getReceipt(actionId) {
    const r = this.receipts.get(actionId);
    return r ? {receipt: r, replay: true} : {blocked: 'unknown-action'};
  }

  // ---- views --------------------------------------------------------------

  groupView(groupId, now = this.now) {
    const g = this.groups.get(groupId);
    if (!g) return null;
    return {
      id: g.id,
      docId: g.docId,
      reasonId: g.reasonId,
      version: g.version,
      lastAt: g.lastAt,
      members: g.members.map(id => this.eventView(id, now))
    };
  }

  eventView(eventId, now = this.now) {
    const ev = this.events.get(eventId);
    if (!ev) return null;
    return {
      id: ev.id,
      groupId: ev.groupId,
      docId: ev.docId,
      reasonId: ev.reasonId,
      kind: ev.kind,
      persistent: ev.persistent,
      toast: ev.toast,
      title: ev.title,
      detail: ev.detail,
      source: ev.source,
      createdAt: ev.createdAt,
      expiresAt: ev.expiresAt,
      version: ev.version,
      expired: this._isExpired(ev, now),
      read: ev.read,
      cleared: ev.cleared !== null,
      clearedAt: ev.cleared ? ev.cleared.clearedAt : null,
      clearedBatchSeq: ev.cleared ? ev.cleared.seq : null,
      visible: ev.cleared === null,
      toastClosed: ev.toastClosed,
      actionId: ev.receipt ? ev.receipt.actionId : null,
      actionVersion: ev.receipt ? ev.receipt.version : ev.version,
      actionStatus: ev.receipt ? 'confirmed' : 'available'
    };
  }

  // Visible list: not cleared and not expired. Expired events remain in
  // `history` (and in timeline) with a note only.
  view(now = this.now) {
    const groups = [];
    const history = [];
    for (const g of this.groups.values()) {
      const members = [];
      for (const id of g.members) {
        const view = this.eventView(id, now);
        // Toasts are transient surfaces. A pure toast never belongs in the
        // inbox list or the history list; it lives only in the toast area.
        if (!view.persistent) continue;
        if (!view.cleared && !view.expired) members.push(view);
        else history.push(view);
      }
      if (members.length) groups.push({
        id: g.id, docId: g.docId, reasonId: g.reasonId,
        version: g.version, lastAt: g.lastAt, members
      });
    }
    const toasts = [];
    for (const id of this.timeline) {
      const view = this.eventView(id, now);
      if (view.toast && !view.toastClosed && !view.expired && !view.cleared) toasts.push(view);
    }
    return {
      now,
      groups,
      history,
      // Toast area: every still-open transient surface, including toasts that
      // share an identity with a persistent member.
      toasts,
      latQueue: this.latQueue.map(ev => ({
        id: ev.id, reasonId: ev.reasonId, docId: ev.docId,
        title: ev.title,
        createdAt: ev.createdAt,
        expiresAt: ev.expiresAt, expiredAtArrival: this._isExpired(ev, now)
      })),
      lateReleased: this.lateReleased,
      actionCounts: this.actionCounts
    };
  }
}

function asSet(list) {
  if (!list || typeof list[Symbol.iterator] !== 'function') return [];
  return new Set(Array.from(list));
}

export {AGGREGATION_WINDOW_MS, DEFAULT_TTL_MS};
