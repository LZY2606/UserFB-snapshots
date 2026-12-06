// Clock abstraction. The engine only ever uses setTimeout/clearTimeout/now,
// so a run can be driven by real time or by a fully manual clock.

export class ManualClock {
  constructor() {
    this.now = 0;
    this._nextId = 1;
    this._timers = new Map();
  }

  setTimeout(fn, delayMs) {
    const id = this._nextId++;
    const at = this.now + Math.max(0, Number(delayMs) || 0);
    this._timers.set(id, { at, fn });
    return id;
  }

  clearTimeout(id) {
    this._timers.delete(id);
  }

  pending() {
    return [...this._timers.values()].map((t) => t.at);
  }

  // Fires every timer due within the interval, in (at, insertion id) order,
  // awaiting async callbacks so they can finish before time moves on.
  async advance(ms) {
    const target = this.now + Math.max(0, Number(ms) || 0);
    for (;;) {
      let next = null;
      for (const [id, timer] of this._timers) {
        if (timer.at > target) continue;
        if (next === null || timer.at < next.timer.at || (timer.at === next.timer.at && id < next.id)) {
          next = { id, timer };
        }
      }
      if (next === null) break;
      this._timers.delete(next.id);
      this.now = next.timer.at;
      await next.timer.fn();
    }
    this.now = target;
  }
}

export class SystemClock {
  constructor() {
    this.origin = Date.now();
  }

  get now() {
    return Date.now() - this.origin;
  }

  setTimeout(fn, delayMs) {
    return setTimeout(fn, Math.max(0, Number(delayMs) || 0));
  }

  clearTimeout(id) {
    clearTimeout(id);
  }
}
