// Application service: sessions + their printers, persistence, and change
// notification.  HTTP is a thin adapter over this class, which keeps the
// behaviour testable without sockets.

import {PrintSession, normalizeSheets} from './engine.js';
import {PrinterSimulator} from './simulator.js';
import {Store} from './store.js';

function pickPrinterSettings(printer) {
  return {
    sessionId: printer.sessionId,
    latencyMs: printer.latencyMs,
    autoAck: printer.autoAck,
    paused: printer.paused,
    linked: printer.linked,
  };
}

export class OfficePrintApp {
  constructor({dataDir = null, latencyMs = 700, persist = true} = {}) {
    this.store = new Store(dataDir);
    this.store.enabled = Boolean(dataDir) && persist;
    this.latencyMs = latencyMs;
    this.sessions = new Map();
    this.printers = new Map();
    this.listeners = new Set();

    if (this.store.enabled) {
      this._load();
    }
  }

  _load() {
    const sessionDocs = this.store.loadSessions();
    for (const doc of sessionDocs) {
      const session = PrintSession.fromJSON(doc);
      this.sessions.set(session.id, session);
    }
    const printerDocs = this.store.loadPrinters();
    for (const doc of printerDocs) {
      if (!this.sessions.has(doc.sessionId)) continue;
      const printer = PrinterSimulator.fromJSON(doc, {
        onReceipt: (receipt) => this._onReceipt(doc.sessionId, receipt),
      });
      this.printers.set(doc.sessionId, printer);
    }
    for (const session of this.sessions.values()) {
      let printer = this.printers.get(session.id);
      if (!printer) {
        printer = new PrinterSimulator({
          sessionId: session.id,
          latencyMs: this.latencyMs,
          onReceipt: (receipt) => this._onReceipt(session.id, receipt),
        });
        this.printers.set(session.id, printer);
      }
      session.onAttemptSent = (attempt) => this._dispatchToPrinter(session, attempt);
      // On restart every sent-but-unacknowledged side is uncertain.  The app
      // must never treat it as success or resend it automatically.
      const interrupted = session.markInterrupted('server-restarted');
      if (interrupted > 0 && printer.linked) {
        // The link that carried the in-flight commands is gone too.
        printer.linkDown();
      }
    }
  }

  persist() {
    if (!this.store.enabled) return;
    this.store.saveSessions([...this.sessions.values()]);
    this.store.savePrinters([...this.printers.values()]);
  }

  subscribe(listener) {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  }

  broadcast() {
    const state = this.getState();
    for (const listener of this.listeners) {
      try {
        listener(state);
      } catch {
        // A broken SSE client must not break the ledger.
      }
    }
  }

  _afterChange() {
    this.persist();
    this.broadcast();
  }

  _printerFor(sessionId) {
    return this.printers.get(sessionId) || null;
  }

  _dispatchToPrinter(session, attempt) {
    const printer = this._printerFor(session.id);
    if (!printer) return;
    printer.accept({
      attemptSeq: attempt.seq,
      sideKey: attempt.sideKey,
      pageId: attempt.pageId,
    });
  }

  _onReceipt(sessionId, receipt) {
    const session = this.sessions.get(sessionId);
    if (!session) return {accepted: false, reason: 'unknown-session'};
    const result = session.receiveAck(receipt);
    this._afterChange();
    return result;
  }

  getSession(sessionId) {
    return this.sessions.get(sessionId) || null;
  }

  createSession(sheets, {latencyMs = this.latencyMs, autoAck = true} = {}) {
    try {
      normalizeSheets(sheets);
    } catch (error) {
      error.status = 400;
      throw error;
    }
    const session = new PrintSession({sheets});
    session.onAttemptSent = (attempt) => this._dispatchToPrinter(session, attempt);
    this.sessions.set(session.id, session);
    const printer = new PrinterSimulator({
      sessionId: session.id,
      latencyMs,
      autoAck,
      onReceipt: (receipt) => this._onReceipt(session.id, receipt),
    });
    this.printers.set(session.id, printer);
    this._afterChange();
    return session;
  }

  timersStop() {
    // Detach every simulator timer. In-flight receipts stay "pending" in the
    // persisted document and are classified as lost on the next load.
    for (const printer of this.printers.values()) printer.clearTimers();
  }

  getState() {
    return {
      serverTime: new Date().toISOString(),
      sessions: [...this.sessions.values()].map((session) => session.getView()),
      printers: [...this.printers.values()].map((printer) => printer.getSnapshot()),
    };
  }

  getSessionBundle(sessionId) {
    const session = this.sessions.get(sessionId);
    if (!session) return null;
    const printer = this._printerFor(sessionId);
    return {
      session: session.getView(),
      printer: printer ? printer.getSnapshot() : null,
    };
  }

  _requireSession(sessionId) {
    const session = this.sessions.get(sessionId);
    if (!session) {
      const error = new Error(`unknown session: ${sessionId}`);
      error.status = 404;
      throw error;
    }
    return session;
  }

  _printerReady(session) {
    const printer = this._printerFor(session.id);
    if (!printer) return {ready: false, reason: 'no-printer'};
    if (printer.paused) return {ready: false, reason: 'printer-paused'};
    if (!printer.linked) return {ready: false, reason: 'printer-link-down'};
    if (session.transport !== 'connected') return {ready: false, reason: 'session-disconnected'};
    return {ready: true};
  }

  start(sessionId) {
    const session = this._requireSession(sessionId);
    // Without a readable receipt the operator has no way to move on, so a
    // session whose printer only queues silently is refused rather than
    // pretending the command was delivered.
    if (this._printerFor(sessionId).paused) return {sent: false, reason: 'printer-paused'};
    const ready = this._printerReady(session);
    if (!ready.ready) return {sent: false, reason: ready.reason};
    const result = session.start();
    this._afterChange();
    return result;
  }

  sendNext(sessionId) {
    const session = this._requireSession(sessionId);
    const ready = this._printerReady(session);
    if (!ready.ready) return {sent: false, reason: ready.reason};
    const result = session.sendNext({via: 'manual'});
    this._afterChange();
    return result;
  }

  ack(sessionId, {sideKey, attemptSeq}) {
    const session = this._requireSession(sessionId);
    const result = session.receiveAck({sessionId, sideKey, attemptSeq});
    this._afterChange();
    return result;
  }

  flip(sessionId) {
    const session = this._requireSession(sessionId);
    if (session.phase !== 'await-flip') {
      return {flipped: false, reason: 'wrong-phase', phase: session.phase};
    }
    const ready = this._printerReady(session);
    if (!ready.ready) return {flipped: false, reason: ready.reason};
    const result = session.confirmFlip();
    this._afterChange();
    return result;
  }

  resolve(sessionId, {sideKey, choice}) {
    const session = this._requireSession(sessionId);
    if (choice === 'reprint') {
      const ready = this._printerReady(session);
      if (!ready.ready) return {resolved: false, reason: ready.reason};
    }
    const result = session.resolveUncertain(sideKey, choice);
    this._afterChange();
    return result;
  }

  cancel(sessionId) {
    const session = this._requireSession(sessionId);
    const result = session.cancel();
    this._afterChange();
    return result;
  }

  disconnect(sessionId, reason = 'transport-lost') {
    const session = this._requireSession(sessionId);
    const result = session.disconnect(reason);
    const printer = this._printerFor(sessionId);
    let printerResult = null;
    if (printer) printerResult = printer.linkDown();
    this._afterChange();
    return {...result, printer: printerResult};
  }

  reconnect(sessionId) {
    const session = this._requireSession(sessionId);
    const result = session.reconnect();
    const printer = this._printerFor(sessionId);
    let printerResult = null;
    if (printer) printerResult = printer.linkUp();
    this._afterChange();
    return {...result, printer: printerResult};
  }

  printerAction(sessionId, action, payload = {}) {
    const session = this._requireSession(sessionId);
    const printer = this._printerFor(sessionId);
    if (!printer) {
      const error = new Error('printer missing for session');
      error.status = 404;
      throw error;
    }
    let result;
    switch (action) {
      case 'pause':
        result = printer.pause();
        break;
      case 'resume':
        result = printer.resume();
        // Registration alone is not a receipt: paused paper stays unacknowledged.
        break;
      case 'flush':
        // Delivers pending receipts; those are still routed through
        // receiveAck by the simulator's onReceipt callback.
        result = printer.flushAll();
        break;
      case 'link-down':
        // Physical link down is the same event the operator-facing disconnect
        // models: the session side must go uncertain too, never silently resend.
        result = this.disconnect(sessionId, 'printer-link-down');
        break;
      case 'link-up':
        result = this.reconnect(sessionId);
        break;
      case 'replay-page':
        result = printer.replayLastPage();
        break;
      case 'reissue-receipt':
        result = printer.reissueReceipt(payload.attemptSeq ?? null);
        break;
      case 'late-receipt':
        result = printer.lateReceipt(payload.attemptSeq);
        break;
      case 'set-latency':
        printer.latencyMs = Math.max(0, Number(payload.latencyMs) || 0);
        result = {latencyMs: printer.latencyMs};
        break;
      case 'auto-ack':
        printer.autoAck = Boolean(payload.enabled);
        result = {autoAck: printer.autoAck};
        break;
      default: {
        const error = new Error(`unknown printer action: ${action}`);
        error.status = 400;
        throw error;
      }
    }
    this._afterChange();
    return result;
  }
}

export function createApp(options = {}) {
  return new OfficePrintApp(options);
}
