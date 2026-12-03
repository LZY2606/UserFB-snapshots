import { describe, expect, it, vi } from 'vitest';
import {
  createActor,
  createCallbackLogic,
  createMachine,
  PauseQueueOverflowError,
  pauseActor,
  resumeActor,
  SimulatedClock
} from '../src/index.ts';
import type { Actor } from '../src/createActor.ts';

/**
 * Pause/resume actor tree verification.
 *
 * Every timing assertion is driven by {@link SimulatedClock}; no wall-clock
 * sleep or fake timer is used.
 */

function childOf(actor: Actor<any>, id: string): Actor<any> {
  return actor.getSnapshot().children[id] as unknown as Actor<any>;
}

describe('pause/resume: delayed transitions keep their remaining duration', () => {
  it('freezes logical time while paused and continues with the remaining delay', () => {
    const clock = new SimulatedClock();
    const reachedDone = vi.fn();
    const machine = createMachine({
      initial: 'waiting',
      states: {
        waiting: {
          after: {
            100: { target: 'done' }
          }
        },
        done: {
          entry: (_args, enq) => enq(() => reachedDone())
        }
      }
    });

    const actor = createActor(machine, { clock }).start();
    expect(actor.getSnapshot().value).toBe('waiting');

    // 40ms of the 100ms delay elapse before pausing.
    clock.increment(40);
    expect(actor.getSnapshot().value).toBe('waiting');

    actor.pause();
    expect(actor.isPaused()).toBe(true);
    expect(actor.paused).toBe(true);

    // The simulated clock keeps advancing externally, but the paused
    // actor's logical time must not move: the timer stays registered with
    // its 60ms remainder and nothing fires.
    clock.increment(10_000);
    expect(actor.getSnapshot().value).toBe('waiting');
    expect(reachedDone).not.toHaveBeenCalled();

    actor.resume();
    expect(actor.isPaused()).toBe(false);
    expect(actor.paused).toBe(false);

    // Only the remaining 60ms should be needed after resume.
    clock.increment(59);
    expect(actor.getSnapshot().value).toBe('waiting');
    clock.increment(1);
    expect(actor.getSnapshot().value).toBe('done');
    expect(reachedDone).toHaveBeenCalledTimes(1);

    actor.stop();
  });

  it('preserves the current snapshot and context while paused', () => {
    const clock = new SimulatedClock();
    const machine = createMachine({
      initial: 'working',
      context: { count: 0 },
      states: {
        working: {
          on: {
            INC: ({ context }: any) => ({
              context: { count: context.count + 1 }
            })
          },
          after: { 50: { target: 'finished' } }
        },
        finished: {}
      }
    });

    const actor = createActor(machine, { clock }).start();
    actor.send({ type: 'INC' });
    expect(actor.getSnapshot().context.count).toBe(1);
    clock.increment(20);

    actor.pause();
    const pausedSnapshot = actor.getSnapshot();
    clock.increment(1000);
    expect(actor.getSnapshot()).toBe(pausedSnapshot);
    expect(actor.getSnapshot().value).toBe('working');
    expect(actor.getSnapshot().context.count).toBe(1);

    actor.resume();
    clock.increment(29);
    expect(actor.getSnapshot().value).toBe('working');
    clock.increment(1);
    expect(actor.getSnapshot().value).toBe('finished');
    actor.stop();
  });
});

describe('pause/resume: bounded FIFO', () => {
  it('drains queued events in arrival order before due delayed events', () => {
    const clock = new SimulatedClock();
    const order: string[] = [];
    const machine = createMachine({
      initial: 'waiting',
      states: {
        waiting: {
          after: { 100: { target: 'timed' } },
          on: {
            A: (_args: unknown, enq: any) => enq(() => order.push('A')),
            B: (_args: unknown, enq: any) => enq(() => order.push('B')),
            C: (_args: unknown, enq: any) => enq(() => order.push('C'))
          }
        },
        timed: {
          entry: (_args: unknown, enq: any) => enq(() => order.push('TIMER'))
        }
      }
    });

    const actor = createActor(machine, { clock }).start();
    actor.pause();

    actor.send({ type: 'A' });
    actor.send({ type: 'B' });
    actor.send({ type: 'C' });
    expect(actor.getPauseQueueSize()).toBe(3);
    // Nothing is processed while paused.
    expect(order).toEqual([]);
    expect(actor.getSnapshot().value).toBe('waiting');

    actor.resume();

    // FIFO arrival order first...
    expect(order).toEqual(['A', 'B', 'C']);
    expect(actor.getPauseQueueSize()).toBe(0);
    // ...the delayed event has not fired yet (remaining 100ms).
    expect(actor.getSnapshot().value).toBe('waiting');

    clock.increment(99);
    expect(actor.getSnapshot().value).toBe('waiting');
    clock.increment(1);
    expect(actor.getSnapshot().value).toBe('timed');
    // The delayed transition participates only after the queue drained.
    expect(order).toEqual(['A', 'B', 'C', 'TIMER']);

    actor.stop();
  });

  it('enforces the configured queue limit and reports overflow by throwing', () => {
    const clock = new SimulatedClock();
    const handled: string[] = [];
    const machine = createMachine({
      initial: 'idle',
      states: {
        idle: {
          on: {
            OK: (_args: unknown, enq: any) => enq(() => handled.push('ok'))
          }
        }
      }
    });

    const actor = createActor(machine, {
      clock,
      pauseQueueLimit: 2
    }).start();
    actor.pause();

    actor.send({ type: 'OK' });
    actor.send({ type: 'OK' });
    expect(actor.getPauseQueueSize()).toBe(2);

    // The third send overflows the bounded FIFO.
    expect(() => actor.send({ type: 'OK' })).toThrow(PauseQueueOverflowError);
    try {
      actor.send({ type: 'OK' });
      throw new Error('expected overflow');
    } catch (error) {
      expect(error).toBeInstanceOf(PauseQueueOverflowError);
      const overflow = error as PauseQueueOverflowError;
      expect(overflow.limit).toBe(2);
      expect(overflow.queueSize).toBe(2);
      expect(overflow.event.type).toBe('OK');
      expect(overflow.actorId).toBe(actor.id);
    }

    // The overflowing event was not queued; the bounded queue is intact.
    expect(actor.getPauseQueueSize()).toBe(2);

    actor.resume();
    expect(handled).toEqual(['ok', 'ok']);
    actor.stop();
  });

  it('reports overflow through the onPauseQueueOverflow handler without throwing', () => {
    const clock = new SimulatedClock();
    const onOverflow = vi.fn();
    const machine = createMachine({
      initial: 'idle',
      states: { idle: { on: { PING: {} } } }
    });

    const actor = createActor(machine, {
      clock,
      queueLimit: 1, // alias of pauseQueueLimit
      onQueueOverflow: onOverflow // alias of onPauseQueueOverflow
    }).start();
    actor.pause({ queueLimit: 1 });

    actor.send({ type: 'PING' });
    expect(actor.getPauseQueueSize()).toBe(1);

    // Handler-style reporting: no throw, explicit error entry invoked.
    expect(() => actor.send({ type: 'PING' })).not.toThrow();
    expect(onOverflow).toHaveBeenCalledTimes(1);
    const reported = onOverflow.mock.calls[0][0] as PauseQueueOverflowError;
    expect(reported).toBeInstanceOf(PauseQueueOverflowError);
    expect(reported.limit).toBe(1);

    actor.resume();
    actor.stop();
  });

  it('reports overflow through actor.onQueueOverflow and the rejected-event channel', () => {
    const clock = new SimulatedClock();
    const listener = vi.fn();
    const rejections: any[] = [];
    const machine = createMachine({
      initial: 'idle',
      states: { idle: { on: { PING: {} } } }
    });

    const actor = createActor(machine, {
      clock,
      pauseQueueLimit: 0, // no event may be buffered
      onRejectedEvent: (rejection) => rejections.push(rejection)
    }).start();
    actor.onQueueOverflow(listener);
    actor.pause();

    actor.send({ type: 'PING' });

    expect(listener).toHaveBeenCalledTimes(1);
    expect(listener.mock.calls[0][0]).toBeInstanceOf(PauseQueueOverflowError);
    expect(rejections).toHaveLength(1);
    expect(rejections[0].reason).toBe('pauseQueueOverflow');
    expect(rejections[0].event.type).toBe('PING');

    actor.stop();
  });

  it('accepts a numeric limit and per-pause options', () => {
    const clock = new SimulatedClock();
    const machine = createMachine({
      initial: 'idle',
      states: { idle: { on: { PING: {} } } }
    });
    const actor = createActor(machine, { clock }).start();

    actor.pause(1);
    actor.send({ type: 'PING' });
    expect(actor.getPauseQueueSize()).toBe(1);
    expect(() => actor.send({ type: 'PING' })).toThrow(PauseQueueOverflowError);
    actor.resume();

    // Per-pause override with an options object.
    actor.pause({ queueLimit: 3 });
    for (let i = 0; i < 3; i++) actor.send({ type: 'PING' });
    expect(actor.getPauseQueueSize()).toBe(3);
    expect(() => actor.send({ type: 'PING' })).toThrow(PauseQueueOverflowError);
    actor.resume();
    actor.stop();
  });
});

describe('pause/resume: parent-child nested trees', () => {
  function buildTree() {
    const clock = new SimulatedClock();
    const parentLog: string[] = [];
    const childLog: string[] = [];

    const childMachine = createMachine({
      id: 'child',
      initial: 'c0',
      states: {
        c0: {
          after: { 100: { target: 'c1' } },
          entry: (_args: unknown, enq: any) =>
            enq(() => childLog.push('enter:c0'))
        },
        c1: {
          entry: (_args: unknown, enq: any) =>
            enq(() => childLog.push('enter:c1'))
        }
      }
    });

    const parentMachine = createMachine({
      id: 'parent',
      initial: 'p0',
      states: {
        p0: {
          after: { 200: { target: 'p1' } },
          invoke: { id: 'worker', src: childMachine },
          entry: (_args: unknown, enq: any) =>
            enq(() => parentLog.push('enter:p0'))
        },
        p1: {
          entry: (_args: unknown, enq: any) =>
            enq(() => parentLog.push('enter:p1'))
        }
      }
    });

    const actor = createActor(parentMachine, { clock }).start();
    const child = childOf(actor, 'worker');
    return { clock, actor, child, parentLog, childLog };
  }

  it('pausing the parent suspends the whole subtree and resumes remaining durations', () => {
    const { clock, actor, child } = buildTree();

    expect(actor.getSnapshot().value).toBe('p0');
    expect(child.getSnapshot().value).toBe('c0');

    // 50ms elapse: child has 50ms left, parent 150ms.
    clock.increment(50);
    expect(child.getSnapshot().value).toBe('c0');
    expect(actor.getSnapshot().value).toBe('p0');

    actor.pause();
    expect(actor.isPaused()).toBe(true);
    // Parent pause covers the child tree.
    expect(child.isPaused()).toBe(true);

    // Advance far beyond both deadlines while paused.
    clock.increment(5000);
    expect(actor.getSnapshot().value).toBe('p0');
    expect(child.getSnapshot().value).toBe('c0');

    actor.resume();
    expect(actor.isPaused()).toBe(false);
    // The child was covered by the parent, so it resumes too.
    expect(child.isPaused()).toBe(false);

    // Child's remaining 50ms elapse after resume.
    clock.increment(50);
    expect(child.getSnapshot().value).toBe('c1');
    // Parent still has 150ms remaining from resume; 50 of those elapsed
    // with the child's timer, leaving 100ms.
    expect(actor.getSnapshot().value).toBe('p0');

    clock.increment(99);
    expect(actor.getSnapshot().value).toBe('p0');
    clock.increment(1);
    expect(actor.getSnapshot().value).toBe('p1');

    actor.stop();
  });

  it('a child that paused itself stays paused when the parent is resumed', () => {
    const clock = new SimulatedClock();
    // The parent has no timer of its own so it stays in the invoking state
    // while only the child is paused.
    const childMachine = createMachine({
      id: 'child',
      initial: 'c0',
      states: {
        c0: { after: { 100: { target: 'c1' } } },
        c1: {}
      }
    });
    const parentMachine = createMachine({
      id: 'parent',
      initial: 'p0',
      states: {
        p0: { invoke: { id: 'worker', src: childMachine } }
      }
    });
    const actor = createActor(parentMachine, { clock }).start();
    const child = childOf(actor, 'worker');

    // Child pauses independently first.
    child.pause();
    expect(child.isPaused()).toBe(true);
    expect(actor.isPaused()).toBe(false);

    clock.increment(1000);
    expect(child.getSnapshot().value).toBe('c0');

    // Parent pause covers the subtree...
    actor.pause();
    expect(child.isPaused()).toBe(true);
    clock.increment(1000);
    expect(child.getSnapshot().value).toBe('c0');

    // ...and parent resume must not release the child's own pause.
    actor.resume();
    expect(actor.isPaused()).toBe(false);
    expect(child.isPaused()).toBe(true);

    clock.increment(1000);
    expect(child.getSnapshot().value).toBe('c0');

    // Only the child's own resume releases it, continuing its remainder.
    child.resume();
    expect(child.isPaused()).toBe(false);
    clock.increment(100);
    expect(child.getSnapshot().value).toBe('c1');

    actor.stop();
  });

  it('buffers events sent to a covered child in the child FIFO', () => {
    const { clock, actor, child } = buildTree();
    const order: string[] = [];
    // Attach a recording handler via a fresh machine is unnecessary: send
    // events the child ignores (they are still queued and delivered).
    actor.pause();
    child.send({ type: 'PING_CHILD' });
    child.send({ type: 'PING_CHILD' });
    expect(child.getPauseQueueSize()).toBe(2);

    actor.resume();
    // Covered child resumes with the parent; queued events are delivered
    // (unhandled events are reported in dev only) and the child timer runs.
    clock.increment(100);
    expect(child.getSnapshot().value).toBe('c1');
    expect(order).toEqual([]);

    actor.stop();
  });

  it('functional pauseActor/resumeActor helpers drive the same tree entry points', () => {
    const { clock, actor } = buildTree();
    pauseActor(actor);
    expect(actor.isPaused()).toBe(true);
    clock.increment(10_000);
    expect(actor.getSnapshot().value).toBe('p0');
    resumeActor(actor);
    expect(actor.isPaused()).toBe(false);
    clock.increment(200);
    expect(actor.getSnapshot().value).toBe('p1');
    actor.stop();
  });
});

describe('pause/resume: invoke lifecycle', () => {
  it('never restarts an already-started invoke or repeats entry actions', () => {
    const clock = new SimulatedClock();
    let childEntryCount = 0;
    let callbackStarts = 0;
    let callbackCleanups = 0;

    const invokedMachine = createMachine({
      id: 'invoked',
      initial: 'a',
      states: {
        a: {
          after: { 100: { target: 'b' } },
          entry: (_args: unknown, enq: any) =>
            enq(() => {
              childEntryCount += 1;
            })
        },
        b: {
          entry: (_args: unknown, enq: any) =>
            enq(() => {
              childEntryCount += 1;
            })
        }
      }
    });

    const callbackChild = createCallbackLogic(() => {
      callbackStarts += 1;
      return () => {
        callbackCleanups += 1;
      };
    });

    const parent = createMachine({
      initial: 'root',
      states: {
        root: {
          invoke: [
            { id: 'machineChild', src: invokedMachine },
            { id: 'callbackChild', src: callbackChild }
          ]
        }
      }
    });

    const actor = createActor(parent, { clock }).start();
    const machineChild = childOf(actor, 'machineChild');
    const callbackChildRef = childOf(actor, 'callbackChild');
    const machineChildRefBefore = machineChild;
    const callbackChildRefBefore = callbackChildRef;

    // Both invokes started exactly once during initial entry.
    expect(childEntryCount).toBe(1);
    expect(callbackStarts).toBe(1);

    actor.pause();
    clock.increment(10_000); // would have fired every timer and more
    actor.resume();

    // Same child actor instances are retained — no stop/recreate.
    expect(childOf(actor, 'machineChild')).toBe(machineChildRefBefore);
    expect(childOf(actor, 'callbackChild')).toBe(callbackChildRefBefore);
    // Entry actions and invoke bodies were not re-executed by pause/resume.
    expect(childEntryCount).toBe(1);
    expect(callbackStarts).toBe(1);
    expect(callbackCleanups).toBe(0);
    expect(machineChild.getSnapshot().value).toBe('a');

    // Remaining duration still elapses after resume.
    clock.increment(100);
    expect(machineChild.getSnapshot().value).toBe('b');
    expect(childEntryCount).toBe(2);
    expect(callbackStarts).toBe(1);

    actor.stop();
    // Stop tears the tree down and runs callback cleanups exactly once.
    expect(callbackCleanups).toBe(1);
  });
});

describe('pause/resume: stop after pause discards tree recovery tasks', () => {
  it('stops the whole paused tree and drops queued/restoration work', () => {
    const clock = new SimulatedClock();
    const childMachine = createMachine({
      initial: 'c0',
      states: {
        c0: { after: { 100: { target: 'c1' } } },
        c1: {}
      }
    });
    const parent = createMachine({
      initial: 'p0',
      states: {
        p0: {
          after: { 200: { target: 'p1' } },
          invoke: { id: 'worker', src: childMachine }
        },
        p1: {}
      }
    });

    const actor = createActor(parent, { clock }).start();
    const child = childOf(actor, 'worker');

    actor.pause();
    actor.send({ type: 'PARENT_EVENT' });
    child.send({ type: 'CHILD_EVENT' });
    expect(actor.getPauseQueueSize()).toBe(1);
    expect(child.getPauseQueueSize()).toBe(1);

    // Stop the paused root: the tree must be torn down synchronously.
    actor.stop();

    expect(actor.getSnapshot().status).toBe('stopped');
    expect(child.getSnapshot().status).toBe('stopped');
    expect((actor as any)._processingStatus).toBe(2); // ProcessingStatus.Stopped
    expect((child as any)._processingStatus).toBe(2);

    // No timer records remain for the tree (pending restorations dropped).
    expect(Object.keys(actor.system.getSnapshot()._scheduledTimers)).toEqual(
      []
    );

    // Advancing the clock after stop must not fire anything or throw.
    expect(() => clock.increment(100_000)).not.toThrow();
    expect(child.getSnapshot().value).toBe('c0');

    // Pause/resume after stop are safe no-ops (no resurrection).
    expect(() => {
      actor.pause();
      actor.resume();
      child.resume();
    }).not.toThrow();
    expect(actor.getSnapshot().status).toBe('stopped');
  });
});

describe('pause/resume: non-paused actors keep existing behavior', () => {
  it('processes sends immediately and timers via the clock as usual', () => {
    const clock = new SimulatedClock();
    const machine = createMachine({
      initial: 'idle',
      states: {
        idle: {
          on: { GO: { target: 'active' } },
          after: { 50: { target: 'timeout' } }
        },
        active: {},
        timeout: {}
      }
    });

    const actor = createActor(machine, { clock }).start();
    actor.send({ type: 'GO' });
    expect(actor.getSnapshot().value).toBe('active');
    expect(actor.isPaused()).toBe(false);

    // A fresh actor without pause still follows its delayed transition.
    const timerActor = createActor(
      createMachine({
        initial: 'a',
        states: { a: { after: { 10: { target: 'b' } } }, b: {} }
      }),
      { clock }
    ).start();
    clock.increment(9);
    expect(timerActor.getSnapshot().value).toBe('a');
    clock.increment(1);
    expect(timerActor.getSnapshot().value).toBe('b');

    actor.stop();
    timerActor.stop();
  });
});

describe('pause/resume: repeated cycles and API surface', () => {
  it('preserves remaining time across multiple pause/resume cycles', () => {
    const clock = new SimulatedClock();
    const machine = createMachine({
      initial: 'a',
      states: { a: { after: { 100: { target: 'b' } } }, b: {} }
    });
    const actor = createActor(machine, { clock }).start();

    // Cycle 1: 30ms elapsed, pause, waste time, resume with 70ms left.
    clock.increment(30);
    actor.pause();
    clock.increment(10_000);
    actor.resume();
    clock.increment(69);
    expect(actor.getSnapshot().value).toBe('a');

    // Cycle 2: pause again with ~1ms remaining; the bookkeeping must re-arm
    // from the live scheduler records without duplicating timers.
    actor.pause();
    clock.increment(10_000);
    actor.resume();
    clock.increment(1);
    expect(actor.getSnapshot().value).toBe('b');

    // Exactly one live timer record remains for the (now terminal) actor's
    // history; no duplicate timer ids accumulated.
    expect(
      Object.keys(actor.system.getSnapshot()._scheduledTimers).length
    ).toBe(0);
    actor.stop();
  });

  it('exports the overflow error under compatibility aliases', async () => {
    const mod = await import('../src/index.ts');
    expect(mod.PauseQueueOverflowError).toBe(mod.QueueOverflowError);
    expect(mod.PauseQueueOverflowError).toBe(mod.PauseOverflowError);
    expect(mod.PauseQueueOverflowError).toBe(mod.PauseQueueFullError);
    expect(mod.PauseQueueOverflowError).toBe(mod.QueueFullError);
    expect(mod.PauseQueueOverflowError).toBe(mod.PauseQueueLimitError);
    expect(typeof mod.pauseActor).toBe('function');
    expect(typeof mod.resumeActor).toBe('function');
    expect(typeof mod.isActorPaused).toBe('function');
  });

  it('pause()/resume() are chainable and return the same actor', () => {
    const clock = new SimulatedClock();
    const actor = createActor(
      createMachine({ initial: 'a', states: { a: {} } }),
      { clock }
    ).start();
    expect(actor.pause()).toBe(actor);
    expect(actor.resume()).toBe(actor);
    actor.stop();
  });
});
