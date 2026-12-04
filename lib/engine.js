/**
 * Deterministic host-dialog broker.
 *
 * The engine owns every request, wait edge and terminal result. It performs
 * no I/O and starts no timers, so the same logic powers the HTTP server, the
 * scenario demos and the checks. The server supplies one monotonically
 * increasing event sequence for every mutation; a terminal result is
 * submitted exactly once and is therefore never changed by a later event.
 */

export const DEFAULT_WINDOWS = [
  {id: 'win-a', name: '应用窗口 A'},
  {id: 'win-b', name: '应用窗口 B'},
];

export const TERMINAL_KINDS = [
  'confirm',
  'cancel',
  'timeout',
  'window-closed',
  'parent-cancelled',
];

const MAX_EVENTS = 400;

function isNonEmptyString(value) {
  return typeof value === 'string' && value.length > 0;
}

function clone(value) {
  return JSON.parse(JSON.stringify(value));
}

export class DialogBroker {
  constructor(options = {}) {
    this.reset(undefined, options.windows ?? DEFAULT_WINDOWS);
  }

  /**
   * Clear all state. A reset issued by the server carries its own sequence
   * number; the sequence stays monotonic across resets.
   */
  reset(seq, windows = DEFAULT_WINDOWS) {
    this.windows = new Map();
    for (const entry of windows) {
      if (!isNonEmptyString(entry.id) || !isNonEmptyString(entry.name)) {
        throw new TypeError('window needs a non-empty id and name');
      }
      this.windows.set(entry.id, {
        id: entry.id,
        name: entry.name,
        closed: false,
        activeRootId: null,
      });
    }
    this.requests = new Map();
    this.arrival = 0;
    this.autoId = 0;
    this.events = [];
    this.lastSeq = 0;
    this.lastCycle = null;
    this.stats = {requestsCreated: 0, terminals: 0, lateEvents: 0, rejectedWaits: 0};
    if (seq !== undefined && seq !== null) {
      if (!Number.isInteger(seq) || seq < 1) throw new TypeError('reset sequence must be a positive integer');
      this.lastSeq = seq;
      this._log(seq, 'reset', {applied: true, detail: 'all state cleared'});
    }
  }

  _takeSeq(seq) {
    if (seq === undefined || seq === null) {
      this.lastSeq += 1;
      return this.lastSeq;
    }
    if (!Number.isInteger(seq) || seq <= this.lastSeq) {
      throw new TypeError(`non-monotonic event sequence: ${seq} after ${this.lastSeq}`);
    }
    this.lastSeq = seq;
    return seq;
  }

  _log(seq, type, fields = {}) {
    const entry = {
      seq,
      type,
      at: new Date().toISOString(),
      applied: fields.applied !== false,
      ...fields,
    };
    this.events.push(entry);
    if (this.events.length > MAX_EVENTS) this.events.splice(0, this.events.length - MAX_EVENTS);
    return entry;
  }

  _fail(seq, type, reason, extra = {}) {
    this.lastCycle = extra.cycle ?? this.lastCycle;
    this._log(seq, type, {
      applied: false,
      reason,
      ...extra,
    });
    return {ok: false, reason, seq, ...extra};
  }

  _window(id) {
    const win = this.windows.get(id);
    return win && !win.closed ? win : null;
  }

  _newId(explicit) {
    if (explicit !== undefined && explicit !== null) {
      if (!isNonEmptyString(explicit)) throw new TypeError('request id must be a non-empty string');
      return explicit;
    }
    do {
      this.autoId += 1;
    } while (this.requests.has(`r${this.autoId}`));
    return `r${this.autoId}`;
  }

  _reqView(req) {
    const ancestors = [];
    let cursor = req.parentId ? this.requests.get(req.parentId) : null;
    const guard = new Set([req.id]);
    while (cursor && !guard.has(cursor.id)) {
      guard.add(cursor.id);
      ancestors.push(cursor.id);
      cursor = cursor.parentId ? this.requests.get(cursor.parentId) : null;
    }
    return {
      id: req.id,
      windowId: req.windowId,
      windowName: this.windows.get(req.windowId)?.name ?? req.windowId,
      title: req.title,
      message: req.message,
      parentId: req.parentId,
      ancestors,
      depth: ancestors.length,
      isChild: Boolean(req.parentId),
      status: req.status,
      active: req.status === 'open',
      draft: req.draft,
      terminal: req.terminal ? clone(req.terminal) : null,
      waitOn: req.waitOn,
      openChildIds: [...this.requests.values()]
        .filter((r) => r.parentId === req.id && !r.terminal)
        .map((r) => r.id),
      waitResolutions: clone(req.waitResolutions),
      childResults: clone(req.childResults),
      timeoutMs: req.timeoutMs,
      createdAtSeq: req.createdAtSeq,
      activatedSeq: req.activatedSeq,
      arrival: req.arrival,
      orphaned: Boolean(req.terminal && req.parentId && !this.requests.get(req.parentId)?.terminal),
    };
  }

  _pendingRoots(windowId) {
    return [...this.requests.values()]
      .filter((r) => r.windowId === windowId && !r.parentId && !r.terminal)
      .sort((a, b) => a.arrival - b.arrival);
  }

  /**
   * Serialise unrelated requests in each window. Explicit children are not
   * part of this queue: they are already open when created, which is how a
   * declared child bypasses its parent's serial wait.
   */
  _normalize() {
    for (const [windowId, window] of this.windows) {
      const pending = this._pendingRoots(windowId);
      let firstOpen = null;
      for (const req of pending) {
        if (window.closed) {
          req.status = 'queued';
          continue;
        }
        if (firstOpen === null && req.status === 'open') {
          firstOpen = req;
        } else if (firstOpen === null) {
          req.status = 'open';
          req.activatedSeq = req.activatedSeq ?? this.lastSeq;
          firstOpen = req;
        } else {
          req.status = 'queued';
        }
      }
      window.activeRootId = window.closed ? null : firstOpen?.id ?? null;
    }
  }

  _resolveWaiters(targetId, terminal, seq) {
    const resolved = [];
    for (const waiter of this.requests.values()) {
      if (waiter.waitOn !== targetId) continue;
      waiter.waitOn = null;
      const resolution = {
        targetId,
        targetWindowId: this.requests.get(targetId)?.windowId ?? null,
        kind: terminal.kind,
        confirmed: terminal.confirmed,
        cancelled: terminal.kind !== 'confirm',
        outcome:
          terminal.kind === 'confirm'
            ? 'confirmed'
            : terminal.kind === 'window-closed'
              ? 'cancelled-window-closed'
              : terminal.kind === 'timeout'
                ? 'cancelled-timeout'
                : terminal.kind === 'parent-cancelled'
                  ? 'cancelled-parent'
                  : 'cancelled-by-user',
        seq,
        targetTerminalSeq: terminal.seq,
      };
      waiter.waitResolutions.push(resolution);
      resolved.push({waiterId: waiter.id, windowId: waiter.windowId, ...resolution});
    }
    return resolved;
  }

  _terminate(req, kind, seq, options = {}) {
    if (req.terminal) return null;
    if (!TERMINAL_KINDS.includes(kind)) throw new TypeError(`unknown terminal kind: ${kind}`);
    if (kind === 'parent-cancelled' || kind === 'timeout') {
      // Forced terminations: an open child is cancelled with the parent rather
      // than blocking. Window close is handled separately: every request owned
      // by the window gets the distinguishable `window-closed` kind itself.
      for (const child of this.requests.values()) {
        if (child.parentId === req.id && !child.terminal) {
          this._terminate(child, 'parent-cancelled', seq, {
            by: options.by ?? 'parent',
            eventType: 'parent-cancelled',
          });
        }
      }
    }
    const terminal = {
      kind,
      confirmed: kind === 'confirm',
      seq,
      by: options.by ?? 'user',
      eventType: options.eventType ?? kind,
      eventSeq: options.eventSeq ?? seq,
    };
    req.terminal = terminal;
    req.status = 'settled';
    this.stats.terminals += 1;

    const droppedEdge = req.waitOn;
    req.waitOn = null;

    const waiters = this._resolveWaiters(req.id, terminal, seq);

    let deliveredToParent = false;
    const parent = req.parentId ? this.requests.get(req.parentId) : null;
    if (parent && !parent.terminal) {
      parent.childResults.push({
        childId: req.id,
        kind,
        confirmed: terminal.confirmed,
        cancelled: kind !== 'confirm',
        outcome:
          kind === 'confirm'
            ? 'confirmed'
            : kind === 'window-closed'
              ? 'cancelled-window-closed'
              : kind === 'timeout'
                ? 'cancelled-timeout'
                : kind === 'parent-cancelled'
                  ? 'cancelled-parent'
                  : 'cancelled-by-user',
        seq,
        draft: req.draft,
      });
      deliveredToParent = true;
    }

    return {terminal, droppedEdge, waiters, deliveredToParent};
  }

  /**
   * Create a request. `parentId` makes it an explicit child dialog, which is
   * open immediately (it may pass its parent's FIFO wait). Root requests wait
   * for the previous root in the same window.
   */
  enqueue(spec = {}, seq) {
    seq = this._takeSeq(seq);
    const type = 'create';
    if (spec.windowId === undefined || spec.windowId === null) {
      return this._fail(seq, type, 'missing-window');
    }
    const window = this.windows.get(spec.windowId);
    if (!window) return this._fail(seq, type, 'unknown-window', {windowId: spec.windowId});
    if (window.closed) return this._fail(seq, type, 'window-closed', {windowId: spec.windowId});

    const id = this._newId(spec.id);
    if (this.requests.has(id)) return this._fail(seq, type, 'duplicate-request-id', {requestId: id});

    if (spec.parentId !== undefined && spec.parentId !== null) {
      const parent = this.requests.get(spec.parentId);
      if (!parent) return this._fail(seq, type, 'unknown-parent', {requestId: id, parentId: spec.parentId});
      if (parent.terminal) {
        return this._fail(seq, type, 'parent-already-settled', {requestId: id, parentId: spec.parentId});
      }
      if (parent.windowId !== spec.windowId) {
        return this._fail(seq, type, 'parent-window-mismatch', {
          requestId: id,
          parentId: spec.parentId,
          parentWindowId: parent.windowId,
          windowId: spec.windowId,
        });
      }
    }

    const timeoutMs =
      Number.isFinite(spec.timeoutMs) && spec.timeoutMs > 0 ? Math.round(spec.timeoutMs) : 0;

    const req = {
      id,
      windowId: spec.windowId,
      title: isNonEmptyString(spec.title) ? spec.title : '确认请求',
      message: isNonEmptyString(spec.message) ? spec.message : '插件请求宿主显示确认框。',
      parentId: spec.parentId ?? null,
      status: 'queued',
      draft: typeof spec.draft === 'string' ? spec.draft : '',
      terminal: null,
      waitOn: null,
      waitResolutions: [],
      childResults: [],
      timeoutMs,
      createdAtSeq: seq,
      activatedSeq: null,
      arrival: ++this.arrival,
      helpLabel: typeof spec.helpLabel === 'string' ? spec.helpLabel : '帮助 / 子请求',
    };

    if (req.parentId) {
      // Explicit child: nested and immediately visible, even if the parent is
      // still waiting behind an unrelated request.
      req.status = 'open';
      req.activatedSeq = seq;
    }

    this.requests.set(id, req);
    this.stats.requestsCreated += 1;
    this._normalize();

    this._log(seq, 'create', {
      applied: true,
      requestId: id,
      windowId: req.windowId,
      parentId: req.parentId,
      status: req.status,
      title: req.title,
      timeoutMs,
    });
    return {ok: true, seq, request: this._reqView(req)};
  }

  setDraft(id, draft, seq) {
    seq = this._takeSeq(seq);
    const req = this.requests.get(id);
    if (!req) return this._fail(seq, 'draft', 'unknown-request', {requestId: id});
    if (req.terminal) {
      this.stats.lateEvents += 1;
      return this._fail(seq, 'draft', 'request-already-settled', {
        requestId: id,
        winnerSeq: req.terminal.seq,
        terminalKind: req.terminal.kind,
      });
    }
    if (typeof draft !== 'string' || draft.length > 2000) {
      return this._fail(seq, 'draft', 'invalid-draft', {requestId: id});
    }
    req.draft = draft;
    this._log(seq, 'draft', {applied: true, requestId: id, draft});
    return {ok: true, seq, requestId: id, draft};
  }

  /**
   * Submit a user action (click / close of the dialog). A request accepts at
   * most one terminal result; the first event sequence wins and everything
   * after it is merely logged as late.
   */
  settle(id, kind, seq, options = {}) {
    seq = this._takeSeq(seq);
    const type = options.eventType ?? `click-${kind}`;
    const req = this.requests.get(id);
    if (!req) return this._fail(seq, type, 'unknown-request', {requestId: id});
    if (req.terminal) {
      this.stats.lateEvents += 1;
      this._log(seq, type, {
        applied: false,
        requestId: id,
        reason: 'already-settled',
        winnerSeq: req.terminal.seq,
        winnerKind: req.terminal.kind,
        attemptedKind: kind,
        late: true,
      });
      return {
        ok: false,
        applied: false,
        late: true,
        reason: 'already-settled',
        seq,
        requestId: id,
        terminal: clone(req.terminal),
        winnerSeq: req.terminal.seq,
      };
    }
    if (!['confirm', 'cancel'].includes(kind)) {
      return this._fail(seq, type, 'invalid-settle-kind', {requestId: id});
    }
    const openChild = [...this.requests.values()].find((r) => r.parentId === id && !r.terminal);
    if (openChild) {
      // The parent can only continue after every declared child returned its
      // result; refusing keeps both dialogs and their drafts intact.
      this._log(seq, type, {
        applied: false,
        requestId: id,
        reason: 'child-still-open',
        childId: openChild.id,
      });
      return {
        ok: false,
        applied: false,
        reason: 'child-still-open',
        seq,
        requestId: id,
        childId: openChild.id,
      };
    }

    const result = this._terminate(req, kind, seq, {
      by: options.by ?? 'user',
      eventType: type,
      eventSeq: seq,
    });
    this._normalize();
    this._log(seq, type, {
      applied: true,
      requestId: id,
      kind,
      confirmed: result.terminal.confirmed,
      deliveredToParent: result.deliveredToParent,
      resolvedWaiters: result.waiters,
    });
    return {
      ok: true,
      applied: true,
      seq,
      requestId: id,
      terminal: clone(result.terminal),
      deliveredToParent: result.deliveredToParent,
      resolvedWaiters: result.waiters,
    };
  }

  /**
   * Timeout event. It is just another numbered event competing with clicks;
   * whichever sequence number is lower wins and the loser is recorded late.
   */
  timeout(id, seq) {
    seq = this._takeSeq(seq);
    const req = this.requests.get(id);
    if (!req) return this._fail(seq, 'timeout', 'unknown-request', {requestId: id});
    if (req.terminal) {
      this.stats.lateEvents += 1;
      this._log(seq, 'timeout', {
        applied: false,
        requestId: id,
        reason: 'already-settled',
        winnerSeq: req.terminal.seq,
        winnerKind: req.terminal.kind,
        late: true,
      });
      return {
        ok: false,
        applied: false,
        late: true,
        reason: 'already-settled',
        seq,
        requestId: id,
        terminal: clone(req.terminal),
        winnerSeq: req.terminal.seq,
      };
    }
    const result = this._terminate(req, 'timeout', seq, {by: 'timeout', eventType: 'timeout'});
    this._normalize();
    this._log(seq, 'timeout', {
      applied: true,
      requestId: id,
      kind: 'timeout',
      deliveredToParent: result.deliveredToParent,
      resolvedWaiters: result.waiters,
    });
    return {
      ok: true,
      applied: true,
      seq,
      requestId: id,
      terminal: clone(result.terminal),
      deliveredToParent: result.deliveredToParent,
      resolvedWaiters: result.waiters,
    };
  }

  /**
   * Register a pending wait edge waiter -> target. Only this edge is refused
   * when it would close a cycle: the waiter's dialog, status and draft are
   * left untouched.
   */
  wait(waiterId, targetId, seq) {
    seq = this._takeSeq(seq);
    const type = 'wait';
    const waiter = this.requests.get(waiterId);
    const target = this.requests.get(targetId);
    if (!waiter) return this._fail(seq, type, 'unknown-waiter', {requestId: waiterId});
    if (!target) return this._fail(seq, type, 'unknown-target', {requestId: targetId});
    if (waiter.terminal) {
      this.stats.lateEvents += 1;
      return this._fail(seq, type, 'waiter-already-settled', {
        requestId: waiterId,
        winnerSeq: waiter.terminal.seq,
      });
    }
    if (waiterId === targetId) {
      const cycle = {seq, waiterId, targetId, path: [waiterId, waiterId], display: `${waiterId}→${waiterId}`};
      this.lastCycle = cycle;
      this.stats.rejectedWaits += 1;
      return this._fail(seq, type, 'cycle', {
        waiterId,
        targetId,
        cycle,
        message: `拒绝等待：${cycle.display} 形成环路`,
        preserved: {status: waiter.status, draft: waiter.draft},
      });
    }
    if (waiter.waitOn === targetId) {
      return this._fail(seq, type, 'already-waiting', {waiterId, targetId});
    }
    if (waiter.waitOn) {
      return this._fail(seq, type, 'waiter-busy', {
        waiterId,
        targetId,
        existingTargetId: waiter.waitOn,
      });
    }
    if (target.terminal) {
      // The target already finished: return the result, do not add a stale
      // edge that could never be resolved.
      const resolution = {
        targetId,
        targetWindowId: target.windowId,
        kind: target.terminal.kind,
        confirmed: target.terminal.confirmed,
        cancelled: target.terminal.kind !== 'confirm',
        outcome: target.terminal.kind === 'confirm' ? 'confirmed' : `cancelled-${target.terminal.kind}`,
        seq,
        targetTerminalSeq: target.terminal.seq,
        resolvedImmediately: true,
      };
      waiter.waitResolutions.push(resolution);
      this._log(seq, type, {
        applied: true,
        requestId: waiterId,
        targetId,
        resolvedImmediately: true,
        resolution,
      });
      return {ok: true, applied: true, seq, resolution, resolvedImmediately: true};
    }

    // Follow target's outgoing wait chain. If it already leads back to the
    // waiter, adding waiter -> target would close a cycle.
    const chain = [targetId];
    const seen = new Set([targetId]);
    let cursor = target;
    let reachesWaiter = false;
    while (cursor?.waitOn) {
      const nextId = cursor.waitOn;
      if (nextId === waiterId) {
        reachesWaiter = true;
        break;
      }
      if (seen.has(nextId)) break; // unrelated pre-existing cycle: not ours
      const next = this.requests.get(nextId);
      if (!next) break;
      seen.add(nextId);
      chain.push(nextId);
      cursor = next;
    }

    if (reachesWaiter) {
      // The closed cycle starts at the target and ends back at the target,
      // e.g. a→b→c→a for the extra edge c→a.
      const cyclePath = [...chain, waiterId, targetId];
      const cycle = {
        seq,
        waiterId,
        targetId,
        path: cyclePath,
        display: cyclePath.join('→'),
      };
      this.lastCycle = cycle;
      this.stats.rejectedWaits += 1;
      return this._fail(seq, type, 'cycle', {
        waiterId,
        targetId,
        cycle,
        message: `拒绝等待：${cycle.display} 形成环路`,
        preserved: {status: waiter.status, draft: waiter.draft},
      });
    }

    waiter.waitOn = targetId;
    this._log(seq, type, {
      applied: true,
      requestId: waiterId,
      targetId,
      waiterWindowId: waiter.windowId,
      targetWindowId: target.windowId,
      crossWindow: waiter.windowId !== target.windowId,
    });
    return {ok: true, applied: true, seq, waiterId, targetId, edge: {from: waiterId, to: targetId}};
  }

  /**
   * Close a window. Only requests owned by that window are cancelled; waiters
   * in other windows receive a distinguishable cancelled resolution and stay
   * open. Nothing here cancels a request owned by a different window.
   */
  closeWindow(windowId, seq) {
    seq = this._takeSeq(seq);
    const type = 'close-window';
    const window = this.windows.get(windowId);
    if (!window) return this._fail(seq, type, 'unknown-window', {windowId});
    if (window.closed) return this._fail(seq, type, 'already-closed', {windowId});

    window.closed = true;
    const owned = [...this.requests.values()]
      .filter((r) => r.windowId === windowId && !r.terminal)
      .sort((a, b) => a.arrival - b.arrival);

    const cancelledIds = [];
    const allWaiters = [];
    for (const req of owned) {
      const result = this._terminate(req, 'window-closed', seq, {
        by: 'window-close',
        eventType: 'close-window',
      });
      cancelledIds.push(req.id);
      if (result?.waiters?.length) allWaiters.push(...result.waiters);
    }
    this._normalize();
    this._log(seq, type, {
      applied: true,
      windowId,
      cancelledRequestIds: cancelledIds,
      resolvedWaiters: allWaiters,
      message: `窗口 ${windowId} 关闭：仅取消其拥有的 ${cancelledIds.length} 个请求`,
    });
    return {
      ok: true,
      seq,
      windowId,
      cancelledRequestIds: cancelledIds,
      resolvedWaiters: allWaiters,
    };
  }

  reopenWindow(windowId, seq) {
    seq = this._takeSeq(seq);
    const type = 'open-window';
    const window = this.windows.get(windowId);
    if (!window) return this._fail(seq, type, 'unknown-window', {windowId});
    if (!window.closed) return this._fail(seq, type, 'already-open', {windowId});
    window.closed = false;
    this._normalize();
    this._log(seq, type, {applied: true, windowId});
    return {ok: true, seq, windowId};
  }

  snapshot() {
    this._normalize();
    const requests = [...this.requests.values()]
      .sort((a, b) => a.arrival - b.arrival)
      .map((r) => this._reqView(r));

    const edges = [];
    for (const req of this.requests.values()) {
      if (!req.waitOn) continue;
      const target = this.requests.get(req.waitOn);
      edges.push({
        from: req.id,
        to: req.waitOn,
        fromWindowId: req.windowId,
        toWindowId: target?.windowId ?? null,
        fromStatus: req.status,
        toStatus: target?.status ?? null,
        fromTerminal: Boolean(req.terminal),
        toTerminal: Boolean(target?.terminal),
        crossWindow: req.windowId !== (target?.windowId ?? req.windowId),
      });
    }

    const windows = [...this.windows.values()].map((w) => {
      const pending = this._pendingRoots(w.id);
      const childOpen = [...this.requests.values()].filter(
        (r) => r.windowId === w.id && r.parentId && !r.terminal && r.status === 'open',
      );
      return {
        id: w.id,
        name: w.name,
        closed: w.closed,
        activeRootId: w.activeRootId,
        queue: pending.map((r) => ({
          id: r.id,
          status: r.status,
          title: r.title,
          parentId: r.parentId,
          arrival: r.arrival,
        })),
        openIds: requests.filter((r) => r.windowId === w.id && r.status === 'open' && !r.terminal).map((r) => r.id),
        nestedOpenIds: childOpen.map((r) => r.id),
        ownedOpenCount: requests.filter((r) => r.windowId === w.id && r.status === 'open' && !r.terminal).length,
      };
    });

    return {
      seq: this.lastSeq,
      windows,
      requests,
      waitEdges: edges,
      cycle: this.lastCycle ? clone(this.lastCycle) : null,
      events: clone(this.events.slice(-80)),
      stats: clone(this.stats),
      serverTime: new Date().toISOString(),
    };
  }
}

export function formatCycle(cycle) {
  if (!cycle) return '';
  return cycle.display ?? cycle.path.join('→');
}

/** Small convenience for scripted demonstrations and tests. */
export function runEvents(engine, requestId, events) {
  const results = [];
  for (const [seq, type] of events) {
    if (type === 'timeout') results.push(engine.timeout(requestId, seq));
    else if (type === 'click-confirm') results.push(engine.settle(requestId, 'confirm', seq));
    else if (type === 'click-cancel') results.push(engine.settle(requestId, 'cancel', seq));
    else throw new TypeError(`unknown event type ${type}`);
  }
  return results;
}
