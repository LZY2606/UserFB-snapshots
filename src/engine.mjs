// DialogHost — deterministic host-side dialog request broker.
//
// Invariants implemented here:
//  * Each request has one unique id, an owning window and an optional explicit parent.
//  * Top-level requests from one window run serially (FIFO).
//  * Only an explicitly parented child may nest inside its parent, bypassing that
//    parent's serial slot.
//  * Cross-request waiting is modelled as directed edges (from -> to). Adding an
//    edge that closes a cycle is rejected; the requesting dialog, its state and
//    its draft input are left untouched.
//  * Every terminal transition (confirm / cancel / timeout / window close) is
//    applied through a single monotonic server sequence. The first terminal
//    event to reach a request settles it; later events are recorded as ignored
//    (so a late click never completes a request twice).
//  * Closing a window cancels only requests owned by that window. Waiters in
//    other windows receive a distinguishable cancellation result whose reason
//    marks it as dependency-cancelled, never as a confirmation.
//  * A parent cannot settle while it still has an open child. When a child
//    settles, its result is handed back to the parent and the parent continues
//    with its original draft intact.

const TERMINAL = new Set(['confirmed', 'cancelled', 'timedout']);

export class DialogHost {
  constructor(options = {}) {
    this.autoTimers = !!options.autoTimers;
    this.seq = 0;
    this.windows = new Map();
    this.requests = new Map();
    this.eventLog = [];
    this.log = [];
    this.lastCycle = null;
    this.listeners = new Set();
    this._resetState();
  }

  _resetState() {
    for (const req of this.requests.values()) {
      if (req.timer) clearTimeout(req.timer);
    }
    this.seq = 0;
    this.windows.clear();
    this.requests.clear();
    this.eventLog = [];
    this.log = [];
    this.lastCycle = null;
  }

  reset() {
    this._resetState();
    this._notify();
    return this.snapshot();
  }

  // ---------------------------------------------------------------- events

  // Live intake: the server stamps a monotonic sequence at arrival time.
  emit(event) {
    const seq = ++this.seq;
    return this._apply({...event, seq: event.seq ?? seq});
  }

  // Deterministic feed: the caller supplies an intended order (a numeric
  // `order` per event, ties keep array order). The server then stamps its own
  // monotonically increasing sequence over that order before applying. This
  // is how "timeout and click arrive at the same time" gets an unambiguous,
  // reproducible outcome while remaining a server-side arbitration.
  feed(events) {
    const ordered = events
      .map((event, index) => ({
        event,
        index,
        order: Number.isFinite(event.order) ? event.order : Number.isFinite(event.seq) ? event.seq : index,
      }))
      .sort((a, b) => a.order - b.order || a.index - b.index)
      .map((x) => x.event);
    const results = [];
    for (const raw of ordered) {
      const stamped = {...raw, seq: ++this.seq};
      results.push(this._apply(stamped));
    }
    return results;
  }

  _apply(event) {
    const seq = event.seq;
    const entry = {
      seq,
      at: Date.now(),
      type: event.type,
      requestId: event.requestId ?? event.id ?? null,
      outcome: 'applied',
      detail: null,
    };
    let result;
    try {
      result = this._dispatch(event);
    } catch (err) {
      entry.outcome = 'error';
      entry.detail = err.message;
      throw err;
    } finally {
      if (result && result.outcome) entry.outcome = result.outcome;
      if (result && result.reason) entry.detail = result.reason;
      if (result && result.cycle) entry.cycle = result.cycle;
      this.eventLog.push(entry);
      if (this.eventLog.length > 400) this.eventLog.shift();
      this._notify();
    }
    return result;
  }

  _dispatch(event) {
    switch (event.type) {
      case 'window-open':
        return this._openWindow(event);
      case 'window-close':
        return this._closeWindow(event);
      case 'request-create':
        return this._createRequest(event);
      case 'input':
        return this._setInput(event);
      case 'click':
        return this._click(event);
      case 'timeout':
        return this._timeout(event);
      case 'wait':
        return this._wait(event);
      default:
        return {ok: false, reason: 'unknown-event', outcome: 'rejected'};
    }
  }

  // ---------------------------------------------------------------- windows

  _openWindow(event) {
    const id = String(event.id);
    if (this.windows.has(id) && this.windows.get(id).open) {
      return {ok: false, reason: 'window-exists', outcome: 'rejected'};
    }
    this.windows.set(id, {id, label: event.label || id, open: true, queue: []});
    this._log(event.seq, 'window-open', id, `打开${event.label || id}`);
    return {ok: true, windowId: id};
  }

  _closeWindow(event) {
    const id = String(event.window ?? event.id);
    const win = this.windows.get(id);
    if (!win) return {ok: false, reason: 'no-window', outcome: 'rejected'};
    if (!win.open) return {ok: false, reason: 'already-closed', outcome: 'rejected'};

    win.open = false;
    const owned = [...this.requests.values()].filter(
      (r) => r.window === id && !r.settled,
    );
    // Settle every open request owned by this window. Owned requests may only
    // have children in the same window (nesting is same-window), so nothing
    // belonging to another window is touched here.
    for (const req of owned) {
      if (!req.settled) {
        // Every owned request is settled in this loop, so suppressing the
        // parent->child cascade keeps each one's own reason (window-closed)
        // and avoids double-settling.
        this._settle(req, 'cancelled', 'window-closed', event, {cancelChildren: false});
      }
    }
    // Any request still queued in this window (should be settled above) is
    // removed defensively.
    win.queue = win.queue.filter((qid) => {
      const q = this.requests.get(qid);
      return q && !q.settled;
    });
    this._log(event.seq, 'window-close', id, `关闭${win.label}：取消 ${owned.length} 个归其所有的请求`);
    return {ok: true, windowId: id, cancelled: owned.map((r) => r.id)};
  }

  // --------------------------------------------------------------- requests

  _createRequest(event) {
    const id = String(event.requestId ?? event.id);
    const windowId = String(event.window);
    const win = this.windows.get(windowId);
    if (!win || !win.open) return {ok: false, reason: 'no-window', outcome: 'rejected'};
    if (this.requests.has(id)) return {ok: false, reason: 'duplicate-id', outcome: 'rejected'};

    const req = {
      id,
      window: windowId,
      parent: event.parent == null ? null : String(event.parent),
      title: event.title || `请求 ${id}`,
      body: event.body || '',
      draft: event.value ?? '',
      value: null,
      state: 'queued',
      status: null,
      reason: null,
      createdAtSeq: event.seq,
      activateSeq: null,
      resultSeq: null,
      waitOn: null,
      children: [],
      lastChildResult: null,
      ignored: [],
      completed: 0,
      timer: null,
      timeoutMs: Number.isFinite(event.timeoutMs) && event.timeoutMs > 0 ? event.timeoutMs : 0,
    };
    this.requests.set(id, req);

    if (req.parent != null) {
      const parent = this.requests.get(req.parent);
      if (!parent) {
        this.requests.delete(id);
        return {ok: false, reason: 'no-parent', outcome: 'rejected'};
      }
      if (parent.settled) {
        this.requests.delete(id);
        return {ok: false, reason: 'parent-settled', outcome: 'rejected'};
      }
      if (parent.state !== 'active' && parent.state !== 'waiting') {
        this.requests.delete(id);
        return {ok: false, reason: 'parent-not-active', outcome: 'rejected'};
      }
      if (parent.children.some((cid) => this.requests.get(cid) && !this.requests.get(cid).settled)) {
        this.requests.delete(id);
        return {ok: false, reason: 'parent-has-open-child', outcome: 'rejected'};
      }
      if (parent.window !== windowId) {
        this.requests.delete(id);
        return {ok: false, reason: 'parent-other-window', outcome: 'rejected'};
      }
      req.state = 'active';
      req.activateSeq = event.seq;
      parent.children.push(id);
      this._armTimer(req, event.seq);
      this._log(event.seq, 'nest-open', id, `${id} 作为 ${parent.id} 的显式子对话框嵌套打开（可越过父的串行等待）`);
      return {ok: true, requestId: id, nestedIn: parent.id};
    }

    win.queue.push(id);
    this._activateHead(win, event.seq);
    this._log(event.seq, 'request-create', id, `${id} 进入 ${win.label} 队列（位置 ${win.queue.indexOf(id) + 1}）`);
    return {ok: true, requestId: id, queued: win.queue.indexOf(id)};
  }

  _armTimer(req, seq) {
    if (!this.autoTimers || !req.timeoutMs) return;
    req.timer = setTimeout(() => {
      req.timer = null;
      if (!req.settled) {
        this.emit({type: 'timeout', requestId: req.id, source: 'timer'});
      }
    }, req.timeoutMs);
  }

  _setInput(event) {
    const req = this.requests.get(String(event.requestId ?? event.id));
    if (!req) return {ok: false, reason: 'no-request', outcome: 'rejected'};
    if (req.settled) return this._ignore(req, event, 'already-settled');
    req.draft = String(event.value ?? req.draft);
    this._log(event.seq, 'input', req.id, `${req.id} 输入更新（已保留）`);
    return {ok: true, requestId: req.id, draft: req.draft};
  }

  _click(event) {
    const req = this.requests.get(String(event.requestId ?? event.id));
    const kind = event.kind === 'cancel' ? 'cancel' : 'confirm';
    if (!req) return {ok: false, reason: 'no-request', outcome: 'rejected'};
    if (req.settled) {
      return this._ignore(req, event, 'already-settled', `${req.id} 已于 seq ${req.resultSeq} 结束，迟到点击被忽略`);
    }
    if (req.state === 'queued') {
      return this._ignore(req, event, 'not-active', `${req.id} 尚未轮到，点击被忽略`);
    }
    if (req.state === 'waiting') {
      return this._ignore(req, event, 'waiting-dependency', `${req.id} 正在等待 ${req.waitOn}，点击被忽略`);
    }
    if (this._openChild(req)) {
      return this._ignore(req, event, 'child-open', `${req.id} 还有打开的子对话框，不能先结束父框`);
    }
    this._settle(
      req,
      kind === 'confirm' ? 'confirmed' : 'cancelled',
      kind === 'confirm' ? 'user-confirm' : 'user-cancel',
      event,
    );
    return {ok: true, requestId: req.id, status: req.status, resultSeq: req.resultSeq};
  }

  _timeout(event) {
    const req = this.requests.get(String(event.requestId ?? event.id));
    if (!req) return {ok: false, reason: 'no-request', outcome: 'rejected'};
    if (req.settled) {
      return this._ignore(req, event, 'already-settled', `${req.id} 已结束，迟到超时被忽略`);
    }
    this._settle(req, 'timedout', 'timeout', event);
    return {ok: true, requestId: req.id, status: 'timedout', resultSeq: req.resultSeq};
  }

  _wait(event) {
    const from = this.requests.get(String(event.from ?? event.requestId));
    const to = this.requests.get(String(event.to ?? event.on));
    if (!from || !to) return {ok: false, reason: 'no-request', outcome: 'rejected'};
    if (from.settled || to.settled) {
      return {ok: false, reason: 'settled', outcome: 'rejected', message: `${from.id}→${to.id} 无法登记：目标或来源已结束`};
    }
    if (from.id === to.id) {
      return this._rejectWait(event, from, to, [from.id, to.id], 'self-wait');
    }
    if (from.state !== 'active') return {ok: false, reason: 'not-active', outcome: 'rejected'};
    if (from.waitOn) {
      return {ok: false, reason: 'already-waiting', outcome: 'rejected', waitOn: from.waitOn};
    }

    const cycle = this._findCycle(from, to);
    if (cycle) return this._rejectWait(event, from, to, this._rotateCycle(cycle, to.id), 'cycle');

    from.waitOn = to.id;
    from.state = 'waiting';
    this._log(event.seq, 'wait', from.id, `${from.id} 登记等待边 ${from.id}→${to.id}（跨请求等待）`);
    return {ok: true, from: from.id, to: to.id};
  }

  // Find a cycle that adding from -> to would create. The path is reported
  // starting at `from` (the request whose new wait is rejected), so the basic
  // a->b, b->c, c->a case displays a→b→c→a. Besides explicit wait edges, a
  // queued request implicitly waits for its window's serial head (it cannot
  // start until that head settles), so those edges are followed too.
  _findCycle(from, to) {
    const path = [from.id];
    const seen = new Set();
    let cur = to;
    while (cur) {
      if (cur.id === from.id) return [...path, from.id];
      path.push(cur.id);
      if (seen.has(cur.id)) return null;
      seen.add(cur.id);
      if (cur.waitOn) {
        cur = this.requests.get(cur.waitOn) || null;
        continue;
      }
      if (cur.state === 'queued' && cur.parent == null) {
        const win = this.windows.get(cur.window);
        const head = win ? this.requests.get(win.queue[0]) : null;
        if (head && head.id !== cur.id) {
          cur = head;
          continue;
        }
      }
      break;
    }
    return null;
  }

  // _findCycle already builds the path starting at `from`, which is the
  // request whose new edge is rejected, so the display keeps that direction:
  // a->b, b->c, then rejected c->a shows as a→b→c→a.
  _rotateCycle(cycle, fromId) {
    const open = cycle.slice(0, -1);
    const start = open.indexOf(fromId);
    const rotated = start >= 0 ? [...open.slice(start), ...open.slice(0, start)] : open;
    return [...rotated, rotated[0]];
  }

  _rejectWait(event, from, to, cycle, reason) {
    const display = cycle.join('→');
    // Rejecting a wait never mutates the requesting dialog: its state, draft
    // input and children stay exactly as they were.
    this.lastCycle = {
      from: from.id,
      to: to.id,
      cycle,
      seq: event.seq,
      message: `拒绝新增等待 ${from.id}→${to.id}：形成环路 ${display}；${from.id} 保持 ${from.state}，已输入内容未清空`,
    };
    this._log(event.seq, 'wait-rejected', from.id, this.lastCycle.message);
    return {
      ok: false,
      reason,
      outcome: 'rejected-cycle',
      from: from.id,
      to: to.id,
      cycle,
      message: this.lastCycle.message,
      state: from.state,
      draftPreserved: from.draft,
    };
  }

  // ---------------------------------------------------------------- settle

  _openChild(req) {
    return req.children.some((cid) => {
      const child = this.requests.get(cid);
      return child && !child.settled;
    });
  }

  _settle(req, status, reason, event, options = {}) {
    if (req.settled) return false;
    if (!TERMINAL.has(status)) throw new Error(`bad status ${status}`);

    req.settled = true;
    req.state = 'settled';
    req.status = status;
    req.reason = reason;
    req.resultSeq = event.seq;
    req.completed += 1;
    if (req.timer) {
      clearTimeout(req.timer);
      req.timer = null;
    }
    // The draft is preserved in every terminal state (so a rejected wait,
    // timeout or cancellation never wipes what the user typed). A confirmed
    // request additionally exposes the committed value.
    if (status === 'confirmed') req.value = req.draft;

    // The request's own outgoing wait edge disappears when it settles.
    if (req.waitOn) {
      this._removeWaitEdge(req.id, req.waitOn);
      req.waitOn = null;
    }

    this._removeFromQueue(req, event.seq);
    this._log(event.seq, 'settle', req.id, `${req.id} → ${status} (${reason}) @seq ${event.seq}`);

    // A parent torn down on its own (e.g. timeout) also cancels its open
    // children. The window-close path settles every owned request itself, so
    // it suppresses this cascade to keep each request's own terminal reason.
    if (options.cancelChildren !== false) {
      for (const cid of req.children) {
        const child = this.requests.get(cid);
        if (child && !child.settled) {
          this._settle(child, 'cancelled', 'parent-cancelled', event);
        }
      }
    }

    // Hand the child result back to the parent; parent simply continues.
    if (req.parent != null) {
      const parent = this.requests.get(req.parent);
      if (parent && !parent.settled) {
        parent.children = parent.children.filter((cid) => cid !== req.id);
        parent.lastChildResult = {
          requestId: req.id,
          status,
          reason,
          resultSeq: req.resultSeq,
        };
        this._log(event.seq, 'child-return', req.id, `${req.id} 的结果(${status}/${reason})交回父请求 ${parent.id}；父框继续`);
      }
    }

    // Resolve requests that are waiting on this one.
    const waiters = [...this.requests.values()].filter(
      (r) => !r.settled && r.waitOn === req.id,
    );
    for (const waiter of waiters) {
      waiter.waitOn = null;
      this._removeWaitEdge(waiter.id, req.id);
      if (status === 'confirmed') {
        waiter.state = 'active';
        waiter.activateSeq = event.seq;
        this._armTimer(waiter, event.seq);
        this._log(event.seq, 'wait-resolved', waiter.id, `${req.id} 已确认，${waiter.id} 解除等待并继续`);
      } else {
        // Never turn a cancellation into a confirmation.
        this._settle(waiter, 'cancelled', 'dependency-cancelled', event);
      }
    }

    return true;
  }

  _removeFromQueue(req, seq) {
    if (req.parent != null) return;
    const win = this.windows.get(req.window);
    if (!win) return;
    const idx = win.queue.indexOf(req.id);
    if (idx !== -1) win.queue.splice(idx, 1);
    this._activateHead(win, seq);
  }

  _activateHead(win, seq) {
    if (!win.open) return;
    const id = win.queue[0];
    if (!id) return;
    const head = this.requests.get(id);
    if (!head || head.settled || head.state !== 'queued') return;
    head.state = 'active';
    head.activateSeq = seq;
    this._armTimer(head, seq);
    this._log(seq, 'activate', head.id, `${head.id} 在 ${win.label} 中轮到执行（串行 FIFO）`);
  }

  _removeWaitEdge(from, to) {
    // Edges are derived from requests' waitOn links; nothing else to mutate.
    void from;
    void to;
  }

  _ignore(req, event, reason, message) {
    req.ignored.push({seq: event.seq, type: event.type, reason});
    const detail = message || `${req.id} 的 ${event.type} 事件被忽略：${reason}`;
    this._log(event.seq, 'ignored', req.id, detail);
    return {ok: false, ignored: true, reason, outcome: 'ignored', requestId: req.id};
  }

  _log(seq, type, requestId, message) {
    this.log.push({seq, type, requestId, message, at: Date.now()});
    if (this.log.length > 300) this.log.shift();
  }

  _notify() {
    for (const fn of this.listeners) {
      try {
        fn();
      } catch {
        // listeners are advisory
      }
    }
  }

  // --------------------------------------------------------------- queries

  getRequest(id) {
    return this.requests.get(String(id)) || null;
  }

  getWindow(id) {
    return this.windows.get(String(id)) || null;
  }

  getWaitEdges() {
    return [...this.requests.values()]
      .filter((r) => r.waitOn)
      .map((r) => ({from: r.id, to: r.waitOn}));
  }

  requestView(req) {
    return {
      id: req.id,
      window: req.window,
      parent: req.parent,
      title: req.title,
      body: req.body,
      draft: req.draft,
      value: req.value,
      state: req.state,
      status: req.status,
      reason: req.reason,
      createdAtSeq: req.createdAtSeq,
      activateSeq: req.activateSeq,
      resultSeq: req.resultSeq,
      waitOn: req.waitOn,
      children: req.children.slice(),
      lastChildResult: req.lastChildResult,
      ignored: req.ignored.slice(),
      completed: req.completed,
      settled: !!req.settled,
      timeoutMs: req.timeoutMs,
    };
  }

  snapshot() {
    return {
      seq: this.seq,
      windows: [...this.windows.values()].map((w) => ({
        id: w.id,
        label: w.label,
        open: w.open,
        queue: w.queue.slice(),
        activeId: w.queue[0] || null,
      })),
      requests: [...this.requests.values()].map((r) => this.requestView(r)),
      edges: this.getWaitEdges(),
      lastCycle: this.lastCycle,
      eventLog: this.eventLog.slice(),
      log: this.log.slice(),
    };
  }

  subscribe(fn) {
    this.listeners.add(fn);
    return () => this.listeners.delete(fn);
  }
}

// Convenience builders used by the HTTP layer and by tests.
export const ops = {
  openWindow: (host, id, label) => host.emit({type: 'window-open', id, label}),
  closeWindow: (host, id) => host.emit({type: 'window-close', window: id}),
  create: (host, spec) => host.emit({type: 'request-create', ...spec}),
  input: (host, id, value) => host.emit({type: 'input', requestId: id, value}),
  click: (host, id, kind = 'confirm') => host.emit({type: 'click', requestId: id, kind}),
  timeout: (host, id) => host.emit({type: 'timeout', requestId: id}),
  wait: (host, from, to) => host.emit({type: 'wait', from, to}),
};
