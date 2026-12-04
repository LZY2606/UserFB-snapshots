// Print-session engine for manual duplex printing.
//
// The engine owns the only authoritative ledger of what the operator actually
// asked the printer to do.  It deliberately knows nothing about HTTP, files or
// timers so the same code is used by the service and by test/checks.mjs.

import {randomUUID} from 'node:crypto';

const PHASES = new Set([
  'printing-fronts',
  'await-flip',
  'printing-backs',
  'completed',
  'cancelled',
]);

const ACTIVE_PHASES = new Set(['printing-fronts', 'printing-backs']);

function nowIso() {
  return new Date().toISOString();
}

function assert(condition, message) {
  if (!condition) throw new Error(message);
}

/**
 * Normalise the "already laid out" input.  Two shapes are accepted:
 *   ["s1", "s2"]                                  (page ids derived from sheet id)
 *   [{id, frontPageId, backPageId}, ...]          (explicit page ids)
 * The returned sheets keep the caller supplied paper order.
 */
export function normalizeSheets(input) {
  assert(Array.isArray(input) && input.length > 0, 'sheets must be a non-empty array');
  const sheetIds = new Set();
  const pageIds = new Set();
  const sheets = input.map((raw, index) => {
    let sheet;
    if (typeof raw === 'string') {
      const id = raw.trim();
      assert(id.length > 0, `sheet at index ${index} has an empty id`);
      sheet = {id, frontPageId: `${id}-front`, backPageId: `${id}-back`};
    } else if (raw && typeof raw === 'object') {
      const id = String(raw.id ?? raw.sheetId ?? '').trim();
      assert(id.length > 0, `sheet at index ${index} has an empty id`);
      const frontPageId = String(raw.frontPageId ?? raw.front ?? `${id}-front`).trim();
      const backPageId = String(raw.backPageId ?? raw.back ?? `${id}-back`).trim();
      assert(frontPageId.length > 0 && backPageId.length > 0,
        `sheet ${id} is missing a front or back page id`);
      sheet = {id, frontPageId, backPageId};
    } else {
      throw new Error(`sheet at index ${index} must be a string or object`);
    }
    assert(!sheetIds.has(sheet.id), `duplicate sheet id: ${sheet.id}`);
    assert(!pageIds.has(sheet.frontPageId),
      `page id used more than once: ${sheet.frontPageId}`);
    assert(!pageIds.has(sheet.backPageId),
      `page id used more than once: ${sheet.backPageId}`);
    assert(sheet.frontPageId !== sheet.backPageId,
      `sheet ${sheet.id} uses the same page id for both sides`);
    sheetIds.add(sheet.id);
    pageIds.add(sheet.frontPageId);
    pageIds.add(sheet.backPageId);
    return {id: sheet.id, frontPageId: sheet.frontPageId, backPageId: sheet.backPageId, index};
  });
  return sheets;
}

export function sideKey(sheetId, side) {
  return `${sheetId}/${side}`;
}

function sideLabel(key) {
  return key;
}

/**
 * A print side progresses through:
 *   pending -> sent -> confirmed
 *                     \-> uncertain -> (operator says printed) confirmed
 *                                  \-> (operator says reprint) pending -> sent ...
 * Unsent sides cancelled before dispatch become dropped.
 */
export class PrintSession {
  constructor({id = randomUUID(), sheets, onAttemptSent = null, createdAt = nowIso()} = {}) {
    this.id = id;
    this.sheets = normalizeSheets(sheets);
    this.phase = 'printing-fronts';
    this.transport = 'connected';
    this.createdAt = createdAt;
    this.updatedAt = createdAt;
    this.revision = 0;
    this.nextAttemptSeq = 1;
    this.attempts = [];
    this.events = [];
    this.onAttemptSent = typeof onAttemptSent === 'function' ? onAttemptSent : null;

    const fronts = this.sheets.map((sheet) => ({
      key: sideKey(sheet.id, 'front'),
      sheetId: sheet.id,
      side: 'front',
      pageId: sheet.frontPageId,
      order: sheet.index,
      state: 'pending',
      attemptSeq: null,
      confirmedAttemptSeq: null,
      resolution: null,
    }));
    const backs = this.sheets
      .slice()
      .reverse()
      .map((sheet) => ({
        key: sideKey(sheet.id, 'back'),
        sheetId: sheet.id,
        side: 'back',
        pageId: sheet.backPageId,
        order: sheet.index,
        state: 'pending',
        attemptSeq: null,
        confirmedAttemptSeq: null,
        resolution: null,
      }));

    this.frontOrder = fronts.map((side) => side.key);
    this.backOrder = backs.map((side) => side.key);
    this.sides = [...fronts, ...backs];
    this._byKey = new Map(this.sides.map((side) => [side.key, side]));

    this._record('session-created', {
      sheetCount: this.sheets.length,
      frontOrder: this.frontOrder,
      backOrder: this.backOrder,
    });
    this.revision = 0;
    this.events[0].revision = 0;
  }

  static fromJSON(data, {onAttemptSent = null} = {}) {
    assert(data && typeof data === 'object', 'session data missing');
    const session = Object.create(PrintSession.prototype);
    session.id = data.id;
    session.sheets = data.sheets;
    session.phase = data.phase;
    assert(PHASES.has(session.phase), `unknown phase: ${session.phase}`);
    session.transport = data.transport === 'connected' ? 'connected' : 'disconnected';
    session.createdAt = data.createdAt;
    session.updatedAt = data.updatedAt;
    session.revision = Number.isInteger(data.revision) ? data.revision : 0;
    session.nextAttemptSeq = data.nextAttemptSeq;
    session.attempts = data.attempts;
    session.events = data.events;
    session.onAttemptSent = typeof onAttemptSent === 'function' ? onAttemptSent : null;
    session.frontOrder = data.frontOrder;
    session.backOrder = data.backOrder;
    session.sides = data.sides;
    session._byKey = new Map(session.sides.map((side) => [side.key, side]));
    return session;
  }

  /** Raw state, suitable for JSON persistence (the view is getView()). */
  getState() {
    return {
      id: this.id,
      sheets: this.sheets,
      phase: this.phase,
      transport: this.transport,
      createdAt: this.createdAt,
      updatedAt: this.updatedAt,
      revision: this.revision,
      nextAttemptSeq: this.nextAttemptSeq,
      attempts: this.attempts,
      events: this.events,
      frontOrder: this.frontOrder,
      backOrder: this.backOrder,
      sides: this.sides,
    };
  }

  getSide(key) {
    return this._byKey.get(key) || null;
  }

  _record(type, details = {}) {
    this.revision += 1;
    this.updatedAt = nowIso();
    const event = {
      seq: this.events.length + 1,
      rev: this.revision,
      type,
      at: this.updatedAt,
      ...details,
    };
    this.events.push(event);
    return event;
  }

  _setPhase(next, details = {}) {
    if (this.phase === next) return;
    const from = this.phase;
    this.phase = next;
    this._record('phase-changed', {from, to: next, ...details});
  }

  _allOf(sideType, state) {
    const order = sideType === 'front' ? this.frontOrder : this.backOrder;
    return order.every((key) => {
      const side = this._byKey.get(key);
      return side.state === state;
    });
  }

  _confirmedCount(sideType) {
    const order = sideType === 'front' ? this.frontOrder : this.backOrder;
    return order.filter((key) => this._byKey.get(key).state === 'confirmed').length;
  }

  getAllSides() {
    return this.sides.map((side) => ({...side, label: sideLabel(side.key)}));
  }

  _findUncertain() {
    return this.sides.find((side) => side.state === 'uncertain') || null;
  }

  _findOutstanding() {
    return this.sides.find((side) => side.state === 'sent') || null;
  }

  /**
   * Start the front run.  Only an untouched, connected session may start.
   */
  start() {
    if (this.phase !== 'printing-fronts' || this.attempts.length > 0) {
      return {sent: false, reason: 'already-started'};
    }
    return this._dispatchNext();
  }

  /**
   * Explicitly ask for the next side of the current run.  Normal flow is
   * driven by accepted acknowledgements; this is the operator's manual kick
   * and also the path used after an operator chooses "reprint".
   */
  sendNext({via = 'manual'} = {}) {
    return this._dispatchNext({via});
  }

  _dispatchNext({via = 'auto'} = {}) {
    if (!ACTIVE_PHASES.has(this.phase)) {
      return {sent: false, reason: this.phase};
    }
    if (this.transport !== 'connected') {
      return {sent: false, reason: 'disconnected'};
    }
    const uncertain = this._findUncertain();
    if (uncertain) {
      return {sent: false, reason: 'uncertain-pending', sideKey: uncertain.key};
    }
    const outstanding = this._findOutstanding();
    if (outstanding) {
      return {sent: false, reason: 'outstanding', sideKey: outstanding.key};
    }

    const order = this.phase === 'printing-fronts' ? this.frontOrder : this.backOrder;
    const nextKey = order.find((key) => this._byKey.get(key).state === 'pending');
    if (!nextKey) {
      // A run can only be empty here if state was changed outside the normal
      // transitions; make the phase consistent instead of silently doing
      // nothing forever.
      if (this.phase === 'printing-fronts' && this._allOf('front', 'confirmed')) {
        this._setPhase('await-flip');
        return {sent: false, reason: 'await-flip'};
      }
      if (this.phase === 'printing-backs' && this._allOf('back', 'confirmed')) {
        this._setPhase('completed');
        return {sent: false, reason: 'completed'};
      }
      return {sent: false, reason: 'no-pending-side'};
    }

    const side = this._byKey.get(nextKey);
    const attempt = {
      seq: this.nextAttemptSeq++,
      sideKey: side.key,
      sheetId: side.sheetId,
      side: side.side,
      pageId: side.pageId,
      state: 'sent',
      sentAt: nowIso(),
      ackedAt: null,
      resolution: null,
      via,
    };
    this.attempts.push(attempt);
    side.state = 'sent';
    side.attemptSeq = attempt.seq;
    side.resolution = null;
    this._record('sent', {
      attemptSeq: attempt.seq,
      sideKey: side.key,
      pageId: side.pageId,
      phase: this.phase,
    });
    if (this.onAttemptSent) {
      try {
        this.onAttemptSent({...attempt}, this);
      } catch (error) {
        this._record('dispatch-error', {
          attemptSeq: attempt.seq,
          sideKey: side.key,
          message: error.message,
        });
      }
    }
    return {sent: true, attempt};
  }

  /**
   * Handle a printer receipt.  The receipt is bound to session + side +
   * attempt sequence.  A receipt for an old attempt can never confirm a newer
   * one, and a duplicate receipt is recorded but never advances the queue.
   */
  receiveAck(input) {
    const {sessionId, sideKey: key, attemptSeq} = input || {};
    const numericSeq = Number(attemptSeq);
    if (sessionId !== this.id) {
      return this._rejectReceipt({
        sideKey: key,
        attemptSeq: numericSeq,
        reason: 'session-mismatch',
      });
    }
    const attempt = this.attempts.find((item) => item.seq === numericSeq);
    if (!attempt) {
      return this._rejectReceipt({sideKey: key, attemptSeq: numericSeq, reason: 'unknown-attempt'});
    }
    const side = this._byKey.get(attempt.sideKey);
    if (!side) {
      return this._rejectReceipt({sideKey: key, attemptSeq: numericSeq, reason: 'unknown-side'});
    }
    if (attempt.sideKey !== key) {
      return this._rejectReceipt({
        sideKey: key,
        attemptSeq: numericSeq,
        reason: 'side-mismatch',
        boundSideKey: attempt.sideKey,
      });
    }
    if (attempt.seq !== side.attemptSeq) {
      return this._rejectReceipt({
        sideKey: key,
        attemptSeq: numericSeq,
        reason: 'stale-attempt',
        currentAttemptSeq: side.attemptSeq,
      });
    }
    if (attempt.state === 'acked') {
      return this._rejectReceipt({
        sideKey: key,
        attemptSeq: numericSeq,
        reason: 'duplicate',
        currentAttemptSeq: side.attemptSeq,
      });
    }
    if (attempt.state !== 'sent' || side.state !== 'sent') {
      return this._rejectReceipt({
        sideKey: key,
        attemptSeq: numericSeq,
        reason: 'not-outstanding',
        attemptState: attempt.state,
        sideState: side.state,
      });
    }

    attempt.state = 'acked';
    attempt.ackedAt = nowIso();
    side.state = 'confirmed';
    side.confirmedAttemptSeq = attempt.seq;
    this._record('ack', {
      attemptSeq: attempt.seq,
      sideKey: side.key,
      pageId: side.pageId,
    });
    const dispatched = this._afterConfirmation(side);
    return {accepted: true, sideKey: side.key, attemptSeq: attempt.seq, dispatched};
  }

  _rejectReceipt(details) {
    this._record('receipt-rejected', details);
    return {accepted: false, ...details};
  }

  _afterConfirmation(side) {
    if (this.phase === 'printing-fronts') {
      if (side.side !== 'front') return null;
      if (this._allOf('front', 'confirmed')) {
        this._setPhase('await-flip', {confirmedFronts: this.frontOrder.length});
        return null;
      }
      return this._dispatchNext({via: 'auto'});
    }
    if (this.phase === 'printing-backs') {
      if (side.side !== 'back') return null;
      if (this._allOf('back', 'confirmed')) {
        this._setPhase('completed', {confirmedBacks: this.backOrder.length});
        return null;
      }
      return this._dispatchNext({via: 'auto'});
    }
    return null;
  }

  /**
   * Simulate losing the printer link.  Every sent-but-unacknowledged side
   * becomes uncertain.  Nothing is retried automatically.
   */
  disconnect(reason = 'transport-lost') {
    if (this.transport === 'disconnected') {
      return {marked: 0, alreadyDisconnected: true};
    }
    this.transport = 'disconnected';
    this._record('disconnect', {reason, phase: this.phase});
    let marked = 0;
    for (const side of this.sides) {
      if (side.state !== 'sent') continue;
      const attempt = this.attempts.find((item) => item.seq === side.attemptSeq);
      if (attempt && attempt.state === 'sent') {
        attempt.state = 'uncertain';
        attempt.resolution = null;
      }
      side.state = 'uncertain';
      marked += 1;
      this._record('side-uncertain', {
        sideKey: side.key,
        attemptSeq: side.attemptSeq,
        pageId: side.pageId,
      });
    }
    return {marked, uncertainSides: this.sides.filter((side) => side.state === 'uncertain').map((side) => side.key)};
  }

  /**
   * Reconnect only restores the link.  It never resends and never turns an
   * uncertain side into success; the operator must classify each side.
   */
  reconnect() {
    if (this.transport === 'connected') {
      return {reconnected: false, uncertainSides: []};
    }
    this.transport = 'connected';
    this._record('reconnect', {phase: this.phase});
    return {
      reconnected: true,
      uncertainSides: this.sides.filter((side) => side.state === 'uncertain').map((side) => side.key),
    };
  }

  /**
   * Operator classification of an uncertain side.
   *   printed -> the paper did come out; record it as confirmed manually.
   *   reprint -> keep the uncertain attempt as history, require a fresh attempt.
   */
  resolveUncertain(key, choice) {
    const side = this._byKey.get(key);
    if (!side) return {resolved: false, reason: 'unknown-side'};
    if (side.state !== 'uncertain') {
      return {resolved: false, reason: 'not-uncertain', sideState: side.state};
    }
    if (choice !== 'printed' && choice !== 'reprint') {
      return {resolved: false, reason: 'invalid-choice'};
    }
    if (choice === 'reprint' && !ACTIVE_PHASES.has(this.phase)) {
      // Records may be resolved after cancellation, but nothing may be sent.
      return {resolved: false, reason: 'session-cancelled'};
    }
    const attempt = this.attempts.find((item) => item.seq === side.attemptSeq);
    assert(attempt, `uncertain side ${key} has no attempt`);

    if (choice === 'printed') {
      attempt.state = 'confirmed-manual';
      attempt.resolution = 'printed';
      side.state = 'confirmed';
      side.confirmedAttemptSeq = attempt.seq;
      side.resolution = 'printed';
      this._record('uncertain-resolved', {
        sideKey: side.key,
        attemptSeq: attempt.seq,
        choice: 'printed',
      });
      const dispatched = this._afterConfirmation(side);
      return {resolved: true, choice, dispatched};
    }

    attempt.resolution = 'reprint';
    side.state = 'pending';
    side.resolution = 'reprint';
    this._record('reprint-requested', {
      sideKey: side.key,
      attemptSeq: attempt.seq,
      pageId: side.pageId,
    });
    // A reprint is sent again only because the operator explicitly chose it
    // and only if the link is back and no other uncertainty remains.
    const dispatched = this._dispatchNext({via: 'reprint'});
    return {resolved: true, choice, dispatched};
  }

  confirmFlip() {
    if (this.phase !== 'await-flip') {
      return {flipped: false, reason: 'wrong-phase', phase: this.phase};
    }
    const uncertain = this._findUncertain();
    if (uncertain) {
      return {flipped: false, reason: 'uncertain-pending', sideKey: uncertain.key};
    }
    this._setPhase('printing-backs', {
      confirmedFronts: this.frontOrder.length,
      operatorConfirmedFlip: true,
    });
    this._record('flip-confirmed', {});
    const dispatched = this._dispatchNext({via: 'auto'});
    return {flipped: true, dispatched};
  }

  /**
   * Cancel drops only sides that were never sent.  Confirmed, sent and
   * uncertain records are retained.  A dispatched side that never got a receipt
   * becomes uncertain rather than disappearing.
   */
  cancel(reason = 'operator-cancelled') {
    if (this.phase === 'completed' || this.phase === 'cancelled') {
      return {cancelled: false, reason: 'finished', phase: this.phase};
    }
    const dropped = [];
    const uncertain = [];
    for (const side of this.sides) {
      if (side.state === 'pending') {
        side.state = 'dropped';
        dropped.push(side.key);
        this._record('side-dropped', {sideKey: side.key, pageId: side.pageId});
      } else if (side.state === 'sent') {
        const attempt = this.attempts.find((item) => item.seq === side.attemptSeq);
        if (attempt && attempt.state === 'sent') attempt.state = 'uncertain';
        side.state = 'uncertain';
        uncertain.push(side.key);
        this._record('side-uncertain', {
          sideKey: side.key,
          attemptSeq: side.attemptSeq,
          reason: 'cancelled-with-outstanding-send',
        });
      }
    }
    this._setPhase('cancelled', {reason, dropped: dropped.length, uncertain: uncertain.length});
    return {cancelled: true, dropped, uncertain};
  }

  /** Mark a message as sent but never acknowledged after e.g. a server restart. */
  markInterrupted(reason = 'server-restarted') {
    const outstanding = this.sides.filter((side) => side.state === 'sent');
    if (outstanding.length === 0) return 0;
    const wasConnected = this.transport;
    this.transport = 'disconnected';
    let marked = 0;
    for (const side of outstanding) {
      const attempt = this.attempts.find((item) => item.seq === side.attemptSeq);
      if (attempt && attempt.state === 'sent') {
        attempt.state = 'uncertain';
        attempt.resolution = null;
      }
      side.state = 'uncertain';
      marked += 1;
      this._record('side-uncertain', {
        sideKey: side.key,
        attemptSeq: side.attemptSeq,
        reason,
      });
    }
    if (wasConnected === 'connected') {
      this._record('disconnect', {reason, phase: this.phase});
    }
    return marked;
  }

  getSummary() {
    const sides = this.sides;
    const sents = this.attempts;
    return {
      totalSides: sides.length,
      frontsConfirmed: this._confirmedCount('front'),
      backsConfirmed: this._confirmedCount('back'),
      confirmedSides: sides.filter((side) => side.state === 'confirmed').length,
      uncertainSides: sides.filter((side) => side.state === 'uncertain').length,
      pendingSides: sides.filter((side) => side.state === 'pending').length,
      droppedSides: sides.filter((side) => side.state === 'dropped').length,
      sentAttempts: sents.length,
      acknowledgedAttempts: sents.filter((attempt) => attempt.state === 'acked').length,
      operatorConfirmedAttempts: sents.filter((attempt) => attempt.state === 'confirmed-manual').length,
      uncertainAttempts: sents.filter((attempt) => attempt.state === 'uncertain').length,
      reprints: this.events.filter((event) => event.type === 'reprint-requested').length,
      manualFlips: this.events.filter((event) => event.type === 'flip-confirmed').length,
      disconnects: this.events.filter((event) => event.type === 'disconnect').length,
      rejectedReceipts: this.events.filter((event) => event.type === 'receipt-rejected').length,
      duplicateReceipts: this.events.filter(
        (event) => event.type === 'receipt-rejected' && event.reason === 'duplicate').length,
      staleReceipts: this.events.filter(
        (event) => event.type === 'receipt-rejected' && event.reason === 'stale-attempt').length,
      revisions: this.revision,
    };
  }

  /**
   * Read model for the browser.  It contains every ledger entry but no
   * rendering-specific decisions.
   */
  getView() {
    const summary = this.getSummary();
    const sideView = (key) => {
      const side = this._byKey.get(key);
      return {...side};
    };
    const attempt = (seq) => this.attempts.find((item) => item.seq === seq) || null;
    return {
      id: this.id,
      phase: this.phase,
      transport: this.transport,
      createdAt: this.createdAt,
      updatedAt: this.updatedAt,
      revision: this.revision,
      sheets: this.sheets.map((sheet) => ({
        ...sheet,
        front: sideView(sideKey(sheet.id, 'front')),
        back: sideView(sideKey(sheet.id, 'back')),
      })),
      fronts: this.frontOrder.map(sideView),
      backs: this.backOrder.map(sideView),
      attempts: this.attempts.map((item) => ({...item})),
      events: this.events.map((event) => ({...event})),
      summary,
      currentSend: (() => {
        const side = this.sides.find((item) => item.state === 'sent');
        return side ? {sideKey: side.key, attempt: attempt(side.attemptSeq)} : null;
      })(),
      uncertain: this.sides.filter((side) => side.state === 'uncertain').map((side) => ({
        ...side,
        attempt: attempt(side.attemptSeq),
      })),
    };
  }
}

export function createSession(options) {
  return new PrintSession(options);
}
