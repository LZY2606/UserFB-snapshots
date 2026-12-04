// Local pausable printer simulator.
//
// It is deliberately separate from the session engine: it owns a physical
// paper ledger (what actually came out of the printer) and a receipt log.
// The session engine only ever learns about paper through delivered receipts.
// That independence is what lets the console contrast "printer paper count"
// with what the app believes was confirmed.

import {randomUUID} from 'node:crypto';

function iso() {
  return new Date().toISOString();
}

function clone(value) {
  return JSON.parse(JSON.stringify(value));
}

export class PrinterSimulator {
  constructor({
    sessionId = null,
    latencyMs = 350,
    autoAck = true,
    paused = false,
    linked = true,
    onReceipt = null,
  } = {}) {
    this.sessionId = sessionId;
    this.latencyMs = Number.isInteger(latencyMs) && latencyMs >= 0 ? latencyMs : 350;
    this.autoAck = autoAck !== false;
    this.paused = Boolean(paused);
    this.linked = linked !== false;
    this.onReceipt = typeof onReceipt === 'function' ? onReceipt : null;

    this.physicalPages = 0;
    this.pages = [];
    this.receipts = [];
    this.pausedCommands = [];
    this._timers = new Map();
    this._lastCommand = null;
  }

  static fromJSON(data, {onReceipt = null} = {}) {
    const sim = new PrinterSimulator({
      sessionId: data.sessionId,
      latencyMs: data.latencyMs,
      autoAck: data.autoAck,
      paused: data.paused,
      linked: data.linked,
      onReceipt,
    });
    sim.physicalPages = data.physicalPages || 0;
    sim.pages = data.pages || [];
    sim.receipts = data.receipts || [];
    sim._lastCommand = data.lastCommand || null;
    // Anything that was mid-flight when the process stopped is gone: mark its
    // receipt lost rather than delivering a stale confirmation later.
    for (const receipt of sim.receipts) {
      if (receipt.state === 'pending') {
        receipt.state = 'lost';
        receipt.lostAt = iso();
        const page = sim.pages.find((entry) => entry.receiptId === receipt.id);
        if (page) page.receiptState = 'lost';
      }
    }
    sim.pausedCommands = [];
    return sim;
  }

  getState() {
    return {
      sessionId: this.sessionId,
      latencyMs: this.latencyMs,
      autoAck: this.autoAck,
      paused: this.paused,
      linked: this.linked,
      physicalPages: this.physicalPages,
      pages: this.pages,
      receipts: this.receipts,
      lastCommand: this._lastCommand,
    };
  }

  newSession(sessionId) {
    this.clearTimers();
    this.sessionId = sessionId;
    this.paused = false;
    this.linked = true;
    this.physicalPages = 0;
    this.pages = [];
    this.receipts = [];
    this.pausedCommands = [];
    this._lastCommand = null;
  }

  clearTimers() {
    for (const timer of this._timers.values()) clearTimeout(timer);
    this._timers.clear();
  }

  pause() {
    this.paused = true;
    for (const timer of this._timers.values()) clearTimeout(timer);
    this._timers.clear();
    return {paused: true};
  }

  resume() {
    this.paused = false;
    const printed = [];
    const commands = this.pausedCommands;
    this.pausedCommands = [];
    for (const command of commands) {
      printed.push(this._print(command));
    }
    this._flushDue();
    return {paused: false, printedQueued: printed.length};
  }

  linkDown() {
    if (!this.linked) return {linked: false, alreadyDown: true};
    this.linked = false;
    for (const timer of this._timers.values()) clearTimeout(timer);
    this._timers.clear();
    // A paused job queue is lost with the link: nothing physically printed.
    const droppedQueued = this.pausedCommands.length;
    this.pausedCommands = [];
    let lost = 0;
    for (const receipt of this.receipts) {
      if (receipt.state === 'pending') {
        receipt.state = 'lost';
        receipt.lostAt = iso();
        const page = this.pages.find((entry) => entry.receiptId === receipt.id);
        if (page) page.receiptState = 'lost';
        lost += 1;
      }
    }
    return {linked: false, lostReceipts: lost, droppedQueued};
  }

  linkUp() {
    if (this.linked) return {linked: true, alreadyUp: true};
    this.linked = true;
    // Deliberately does not deliver lost receipts and never re-prints.
    return {linked: true};
  }

  /**
   * Receive a print command from the app.
   *   command = {attemptSeq, sideKey, pageId}
   * Returns the physical page entry (or a queued marker while paused).
   */
  accept(command) {
    if (!command || !Number.isInteger(Number(command.attemptSeq))) {
      throw new Error('printer command needs attemptSeq');
    }
    const normal = {
      attemptSeq: Number(command.attemptSeq),
      sideKey: String(command.sideKey),
      pageId: String(command.pageId),
    };
    this._lastCommand = normal;
    if (this.paused) {
      this.pausedCommands.push(normal);
      return {queued: true, ...normal};
    }
    return this._print(normal, false);
  }

  _print(command, duplicate) {
    this.physicalPages += 1;
    const printedAt = iso();
    const receipt = {
      id: randomUUID(),
      sessionId: this.sessionId,
      attemptSeq: command.attemptSeq,
      sideKey: command.sideKey,
      pageId: command.pageId,
      printedAt,
      printerPage: this.physicalPages,
      state: this.linked ? 'pending' : 'lost',
    };
    if (!this.linked) receipt.lostAt = printedAt;
    this.receipts.push(receipt);
    const page = {
      printerPage: this.physicalPages,
      attemptSeq: command.attemptSeq,
      sideKey: command.sideKey,
      pageId: command.pageId,
      side: command.sideKey.split('/')[1] || null,
      printedAt,
      duplicate: Boolean(duplicate),
      receiptId: receipt.id,
      receiptState: receipt.state,
      heldByPause: false,
    };
    this.pages.push(page);
    if (this.linked && this.autoAck && !this.paused) {
      this._schedule(receipt);
    }
    return {queued: false, page, receipt};
  }

  _schedule(receipt) {
    const delay = Math.max(0, this.latencyMs);
    const timer = setTimeout(() => {
      this._timers.delete(receipt.id);
      this._fire(receipt.id);
    }, delay);
    if (typeof timer.unref === 'function') timer.unref();
    this._timers.set(receipt.id, timer);
  }

  _fire(receiptId) {
    const receipt = this.receipts.find((item) => item.id === receiptId);
    if (!receipt || receipt.state !== 'pending') return;
    if (this.paused) return; // stays pending until resume()
    if (!this.linked) {
      this._markLost(receipt);
      return;
    }
    this._deliver(receipt);
  }

  _markLost(receipt) {
    receipt.state = 'lost';
    receipt.lostAt = iso();
    const page = this.pages.find((entry) => entry.receiptId === receipt.id);
    if (page) page.receiptState = 'lost';
  }

  _deliver(receipt) {
    receipt.state = 'delivered';
    receipt.deliveredAt = iso();
    const page = this.pages.find((entry) => entry.receiptId === receipt.id);
    if (page) page.receiptState = 'delivered';
    if (this.onReceipt) {
      this.onReceipt(clone(receipt));
    }
  }

  _flushDue() {
    if (this.paused || !this.linked) return 0;
    let delivered = 0;
    for (const receipt of this.receipts) {
      if (receipt.state !== 'pending') continue;
      this._deliver(receipt);
      delivered += 1;
    }
    return delivered;
  }

  /** Deliver every pending receipt now. Useful for deterministic tests. */
  flushAll() {
    if (this.paused) return {delivered: 0, paused: true};
    if (!this.linked) {
      let lost = 0;
      for (const receipt of this.receipts) {
        if (receipt.state === 'pending') {
          this._markLost(receipt);
          lost += 1;
        }
      }
      return {delivered: 0, lost};
    }
    let delivered = 0;
    for (const receipt of this.receipts.slice()) {
      if (receipt.state !== 'pending') continue;
      const timer = this._timers.get(receipt.id);
      if (timer) {
        clearTimeout(timer);
        this._timers.delete(receipt.id);
      }
      this._deliver(receipt);
      delivered += 1;
    }
    return {delivered};
  }

  /**
   * Physically print the last command a second time. This is a paper
   * duplicate: the printer paper count goes up and a duplicate receipt is
   * emitted, which the session must reject.
   */
  replayLastPage() {
    if (!this._lastCommand) return {printed: false, reason: 'nothing-to-replay'};
    if (this.paused) return {printed: false, reason: 'printer-paused'};
    const result = this._print(this._lastCommand, true);
    if (this.autoAck && this.linked) {
      // _print already scheduled; just return info.
    }
    return {printed: true, page: result.page, receipt: result.receipt};
  }

  /** Emit a second receipt for an already acknowledged attempt, no paper. */
  reissueReceipt(attemptSeq = null) {
    const target = attemptSeq === null
      ? this.receipts[this.receipts.length - 1]
      : this.receipts.find((item) => item.attemptSeq === Number(attemptSeq));
    if (!target) return {issued: false, reason: 'no-receipt'};
    const receipt = {
      ...target,
      id: randomUUID(),
      reprintedReceipt: true,
      state: 'pending',
      printedAt: iso(),
    };
    delete receipt.deliveredAt;
    delete receipt.lostAt;
    this.receipts.push(receipt);
    if (!this.linked) {
      this._markLost(receipt);
      return {issued: false, reason: 'link-down', receipt};
    }
    this._deliver(receipt);
    return {issued: true, receipt};
  }

  /** Send a receipt for an arbitrary old attempt (late arrival). */
  lateReceipt(attemptSeq) {
    const target = this.receipts.find((item) => item.attemptSeq === Number(attemptSeq));
    if (!target) return {issued: false, reason: 'no-receipt'};
    if (!this.linked) return {issued: false, reason: 'link-down'};
    const receipt = {...target, id: randomUUID(), late: true, state: 'delivered', deliveredAt: iso()};
    this.receipts.push(receipt);
    if (this.onReceipt) this.onReceipt(clone(receipt));
    return {issued: true, receipt};
  }

  getPaperCounts() {
    const fronts = this.pages.filter((page) => page.side === 'front').length;
    const backs = this.pages.filter((page) => page.side === 'back').length;
    const duplicates = this.pages.filter((page) => page.duplicate).length;
    return {
      total: this.physicalPages,
      fronts,
      backs,
      duplicates,
      deliveredReceipts: this.receipts.filter((receipt) => receipt.state === 'delivered').length,
      lostReceipts: this.receipts.filter((receipt) => receipt.state === 'lost').length,
      pendingReceipts: this.receipts.filter((receipt) => receipt.state === 'pending').length,
      queuedCommands: this.pausedCommands.length,
    };
  }

  getSnapshot() {
    return {
      sessionId: this.sessionId,
      paused: this.paused,
      linked: this.linked,
      autoAck: this.autoAck,
      latencyMs: this.latencyMs,
      paper: this.getPaperCounts(),
      pages: this.pages.map((page) => ({...page})),
      receipts: this.receipts.map((receipt) => ({...receipt})),
    };
  }
}
