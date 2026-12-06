// Data-driven step interpreter shared by the suite-fixture host and test
// children. Steps are plain data objects, so no manifest-supplied code is
// ever imported or evaluated.
//
// Pause points: a pause request is honoured at step boundaries and also in
// the middle of a long sleep (sleeps are sliced), so a long-running step can
// be observed paused without aborting it.

export class StepFailure extends Error {
  constructor(message) {
    super(message);
    this.name = 'StepFailure';
  }
}

export class Cancelled extends Error {
  constructor() {
    super('cancelled');
    this.name = 'Cancelled';
  }
}

export class StepMachine {
  constructor({ emit, onPauseState }) {
    this.emit = emit;
    this.onPauseState = onPauseState || (() => {});
    this.pauseRequested = false;
    this.cancelled = false;
    this.paused = false;
    this.waiters = new Set();
    this.sleepSliceMs = 40;
  }

  requestPause() {
    if (this.pauseRequested || this.paused) return;
    this.pauseRequested = true;
    this.wake('pause');
  }

  resume() {
    if (!this.pauseRequested && !this.paused) return;
    this.pauseRequested = false;
    this.wake('resume');
  }

  cancel() {
    this.cancelled = true;
    this.wake('cancel');
  }

  wake(reason) {
    for (const waiter of [...this.waiters]) {
      this.waiters.delete(waiter);
      waiter.resolve(reason);
    }
  }

  _wait() {
    return new Promise((resolve) => {
      this.waiters.add({ resolve });
    });
  }

  async _dopause(stepIndex) {
    if (this.paused) return;
    this.paused = true;
    this.pauseRequested = false;
    this.onPauseState(true);
    this.emit('pause', { step: stepIndex });
    const reason = await this._wait();
    this.paused = false;
    this.onPauseState(false);
    if (reason === 'cancel' || this.cancelled) throw new Cancelled();
    this.emit('resume', { step: stepIndex });
  }

  // Honours a pause request at a safe point between observable actions.
  async checkpoint(stepIndex) {
    if (this.cancelled) throw new Cancelled();
    if (this.pauseRequested) await this._dopause(stepIndex);
    if (this.cancelled) throw new Cancelled();
  }

  // Real-time sleep in slices so pause/cancel stay responsive mid-step.
  async _sleepOnce(ms, stepIndex) {
    let remaining = Math.max(0, Number(ms) || 0);
    while (remaining > 0) {
      if (this.cancelled) return 'cancel';
      if (this.pauseRequested) await this._dopause(stepIndex);
      const slice = Math.min(remaining, this.sleepSliceMs);
      const reason = await new Promise((resolve) => {
        const timer = setTimeout(() => {
          this.waiters.delete(entry);
          resolve('timer');
        }, slice);
        const entry = {
          resolve: (why) => {
            clearTimeout(timer);
            resolve(why);
          },
        };
        this.waiters.add(entry);
      });
      if (reason === 'cancel') return 'cancel';
      remaining -= slice;
      // A pause wake returns early; the next loop iteration handles it.
    }
    return 'timer';
  }

  async gate(label) {
    const reason = await this._wait();
    this.emit('gate', { label: String(label ?? ''), reason });
    if (reason === 'cancel') throw new Cancelled();
  }

  async runSteps(steps, { phase, fixtureId } = {}) {
    const list = Array.isArray(steps) ? steps : [];
    for (let i = 0; i < list.length; i++) {
      await this.checkpoint(i);
      const step = list[i] || {};
      if (typeof step.sleep_ms === 'number') {
        const reason = await this._sleepOnce(step.sleep_ms, i);
        if (reason === 'cancel') throw new Cancelled();
      }
      if (typeof step.gate === 'string') {
        await this.gate(step.gate);
      }
      if (step.pause === true) {
        this.pauseRequested = true;
        await this.checkpoint(i);
      }
      if (step.fail === true) {
        throw new StepFailure(String(step.reason || `${phase} failed at step ${i}`));
      }
      if (step.crash === true) {
        this.emit('crash_intent', { fixtureId: fixtureId ?? null, step: i });
        process.exit(Number(step.exit_code) || 7);
      }
      if (step.note !== undefined) {
        this.emit('note', { fixtureId: fixtureId ?? null, note: String(step.note) });
      }
    }
    return true;
  }
}
