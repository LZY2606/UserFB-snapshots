import { describe, test } from 'node:test';
import assert from 'node:assert/strict';
import {
  createActor,
  createMachine,
  machineFromJSON,
  type TransitionInspectionEvent
} from '../packages/core/src/index.ts';
import { createPageFlowMachine } from './pageStateExample.ts';

/**
 * Centralized regression coverage for state-level `defer: ['EVENT', ...]`.
 *
 * All send ordering is manual and synchronous: every scenario drives the
 * actor with explicit `send(...)` calls (and one transition-action self-send
 * to prove mailbox tail ordering). No real timers, clocks or delayed events
 * are used. The feature lives in the single machine actor; no application-side
 * collector actor is involved.
 */

type AnyInspection = TransitionInspectionEvent & {
  deferred?: any[];
  deferredRelease?: any;
};

function inspectTransitions(): {
  transitions: AnyInspection[];
  inspect: (event: unknown) => void;
} {
  const transitions: AnyInspection[] = [];
  return {
    transitions,
    inspect(event: unknown) {
      const ev = event as { type?: string };
      if (ev.type === '@xstate.transition') {
        transitions.push(event as AnyInspection);
      }
    }
  };
}

const deferFacets = (events: AnyInspection[]) =>
  events.flatMap((event) => event.deferred ?? []);

const releaseFacets = (events: AnyInspection[]) =>
  events.map((event) => event.deferredRelease).filter(Boolean) as any[];

const coordinatorOf = (actor: unknown) =>
  (actor as { _deferCoordinator?: { pendingCount: number } })._deferCoordinator;

describe('defer configuration', () => {
  test('stashes only unhandled declared external events and suppresses unhandled reporting', () => {
    const unhandled: string[] = [];
    const { transitions, inspect } = inspectTransitions();
    const machine = createMachine({
      id: 'basic',
      initial: 'idle',
      states: {
        idle: {
          defer: ['SAVE', 'OPEN'],
          on: { GO: { target: 'done' } }
        },
        done: { type: 'final' }
      }
    });
    const actor = createActor(machine, {
      inspect,
      onUnhandledEvent: (event) => unhandled.push(event.type)
    }).start();

    const saveEvent = { type: 'SAVE', draft: 'a' };
    actor.send(saveEvent);
    actor.send({ type: 'OPEN' });

    assert.equal(actor.getSnapshot().value, 'idle');
    assert.equal(coordinatorOf(actor)?.pendingCount, 2);
    assert.deepEqual(unhandled, [], 'deferred events are not reported as unhandled');

    const deferred = deferFacets(transitions);
    assert.equal(deferred.length, 2);
    assert.equal(deferred[0].eventType, 'SAVE');
    assert.equal(deferred[1].eventType, 'OPEN');
    assert.equal(deferred[0].ownerStateId, 'basic.idle');
    assert.deepEqual(deferred[0].ownerPath, ['idle']);
    // No parallel ancestor: the release region is the whole machine.
    assert.deepEqual(deferred[0].regionPath, []);
    assert.equal(deferred[0].regionStateId, 'basic');
    assert.ok(deferred[0].recordId.startsWith('xstate-defer-record-'));
    assert.ok(deferred[0].entryId.startsWith('xstate-defer-entry-'));

    // A transition the state DOES handle keeps the original macrostep behavior.
    actor.send({ type: 'GO' });
    assert.equal(actor.getSnapshot().value, 'done');
    actor.stop();
  });

  test('an event handled by a current transition is never stashed', () => {
    let saveActions = 0;
    const { transitions, inspect } = inspectTransitions();
    const machine = createMachine({
      id: 'handled',
      initial: 'ready',
      states: {
        ready: {
          defer: ['SAVE'],
          on: {
            SAVE: () => {
              saveActions += 1;
              return {};
            }
          }
        }
      }
    });
    const actor = createActor(machine, { inspect }).start();
    actor.send({ type: 'SAVE' });
    assert.equal(saveActions, 1, 'the handling action runs');
    assert.equal(deferFacets(transitions).length, 0, 'no deferral record');
    assert.equal(coordinatorOf(actor)?.pendingCount ?? 0, 0);
    actor.stop();
  });

  test('machines without defer declarations keep the original unhandled behavior', () => {
    const unhandled: string[] = [];
    const machine = createMachine({
      id: 'plain',
      initial: 'idle',
      states: {
        idle: { on: { GO: { target: 'done' } } },
        done: {}
      }
    });
    const actor = createActor(machine, {
      onUnhandledEvent: (event) => unhandled.push(event.type)
    }).start();
    actor.send({ type: 'NOPE' });
    assert.deepEqual(unhandled, ['NOPE']);
    actor.send({ type: 'GO' });
    assert.equal(actor.getSnapshot().value, 'done');
    actor.stop();
  });
});

describe('release ordering and mailbox tail', () => {
  test('releases records in arrival order after exit, behind events already queued', () => {
    const order: string[] = [];
    const { transitions, inspect } = inspectTransitions();
    const machine = createMachine({
      id: 'order',
      initial: 'editor',
      states: {
        editor: {
          defer: ['SAVE', 'OPEN'],
          on: {
            CLOSE: (args: any, enq: any) => {
              order.push('close');
              // An external-shaped event queued during the releasing turn's
              // effects: it must sit ahead of the appended release records.
              enq.sendTo(args.self, { type: 'MAILBOX_FIRST' });
              return { target: 'closed' };
            }
          }
        },
        closed: {
          on: {
            MAILBOX_FIRST: () => {
              order.push('mailbox-first');
              return {};
            },
            SAVE: () => {
              order.push('save');
              return {};
            },
            OPEN: () => {
              order.push('open');
              return {};
            }
          }
        }
      }
    });
    const actor = createActor(machine, { inspect }).start();

    const saveEvent = { type: 'SAVE', n: 1 };
    const openEvent = { type: 'OPEN', n: 2 };
    actor.send(saveEvent);
    actor.send(openEvent);
    actor.send({ type: 'CLOSE' });

    assert.deepEqual(order, [
      'close',
      'mailbox-first',
      'save',
      'open'
    ]);
    assert.equal(actor.getSnapshot().value, 'closed');

    const releases = releaseFacets(transitions);
    assert.equal(releases.length, 2);
    assert.equal(releases[0].eventType, 'SAVE');
    assert.equal(releases[1].eventType, 'OPEN');
    const deferred = deferFacets(transitions);
    assert.equal(releases[0].recordId, deferred[0].recordId);
    assert.equal(releases[1].recordId, deferred[1].recordId);
    // The release transition events carry the original event objects.
    const releaseTransitionEvents = transitions.filter(
      (event) => event.deferredRelease
    );
    assert.equal(releaseTransitionEvents[0].event, saveEvent);
    assert.equal(releaseTransitionEvents[1].event, openEvent);
    actor.stop();
  });
});

describe('hierarchy ownership', () => {
  test('inner and outer both declare the event: the innermost declarer owns it', () => {
    const order: string[] = [];
    const { transitions, inspect } = inspectTransitions();
    const machine = createMachine({
      id: 'hier',
      initial: 'outer',
      states: {
        outer: {
          defer: ['SAVE'],
          initial: 'inner',
          states: {
            inner: {
              defer: ['SAVE'],
              initial: 'busy',
              states: { busy: {} },
              on: { LEAVE_INNER: { target: 'ready' } }
            },
            ready: {
              on: {
                SAVE: () => {
                  order.push('ready:SAVE');
                  return {};
                }
              }
            }
          }
        }
      }
    });
    const actor = createActor(machine, { inspect }).start();

    actor.send({ type: 'SAVE' });
    const deferred = deferFacets(transitions);
    assert.equal(deferred.length, 1, 'only one bucket owns the event');
    assert.equal(deferred[0].ownerStateId, 'hier.outer.inner');
    assert.deepEqual(deferred[0].ownerPath, ['outer', 'inner']);

    // Exiting the inner state (but staying in outer) releases its record to
    // the outer branch's ready state.
    actor.send({ type: 'LEAVE_INNER' });
    assert.deepEqual(order, ['ready:SAVE']);
    assert.deepEqual(actor.getSnapshot().value, { outer: 'ready' });

    const releases = releaseFacets(transitions);
    assert.equal(releases.length, 1);
    assert.equal(releases[0].recordId, deferred[0].recordId);
    assert.equal(releases[0].ownerStateId, 'hier.outer.inner');

    const releaseTransition = transitions.find((event) => event.deferredRelease)!;
    assert.ok(
      releaseTransition.microsteps.some(
        (transition: any) => transition.source?.id === 'hier.outer.ready'
      ),
      'release is selected by the replacement branch, not the exited owner'
    );
    actor.stop();
  });

  test('a released event still unhandled is re-deferred by the outer same-name declarer', () => {
    const order: string[] = [];
    const { transitions, inspect } = inspectTransitions();
    const machine = createMachine({
      id: 'cascade',
      initial: 'outer',
      states: {
        outer: {
          defer: ['SAVE'],
          initial: 'inner',
          states: {
            inner: {
              defer: ['SAVE'],
              initial: 'busy',
              states: { busy: {} },
              on: { EXIT_INNER: { target: 'innerPage' } }
            },
            innerPage: {}
          },
          on: { EXIT_OUTER: { target: 'final' } }
        },
        final: {
          on: {
            SAVE: () => {
              order.push('final:SAVE');
              return {};
            }
          }
        }
      }
    });
    const actor = createActor(machine, { inspect }).start();

    actor.send({ type: 'SAVE' }); // R1 owned by the inner entry
    actor.send({ type: 'EXIT_INNER' }); // inner exits -> R1 released; outer re-stashes as R2
    assert.deepEqual(order, []);
    actor.send({ type: 'EXIT_OUTER' }); // outer exits -> R2 released to final
    assert.deepEqual(order, ['final:SAVE']);

    const deferred = deferFacets(transitions);
    const releases = releaseFacets(transitions);
    assert.equal(deferred.length, 2, 'inner stashes first, outer re-stashes the release');
    assert.equal(deferred[0].ownerStateId, 'cascade.outer.inner');
    assert.equal(deferred[1].ownerStateId, 'cascade.outer');
    assert.equal(deferred[1].sourceRecordId, deferred[0].recordId,
      'the re-deferral facet links back to the released record');
    assert.equal(releases.length, 2);
    assert.equal(releases[0].recordId, deferred[0].recordId);
    assert.equal(releases[1].recordId, deferred[1].recordId);
    actor.stop();
  });
});

describe('entry-incarnation identity', () => {
  test('state self-reentry releases the old entry records exactly once', () => {
    const order: string[] = [];
    const { transitions, inspect } = inspectTransitions();
    const machine = createMachine({
      id: 'reenter',
      initial: 'page',
      context: { ready: false },
      states: {
        page: {
          defer: ['SAVE'],
          on: {
            REENTER: (args: any) => ({
              target: 'page',
              reenter: true,
              context: { ready: true }
            }),
            SAVE: (args: any) => {
              if (!args.context.ready) {
                // Guarded handler not enabled yet: selection rejects it and
                // the defer declaration captures the event.
                return undefined;
              }
              order.push('page:SAVE');
              return {};
            }
          }
        }
      }
    });
    const actor = createActor(machine, { inspect }).start();

    actor.send({ type: 'SAVE' });
    assert.deepEqual(order, []);
    const firstDefer = deferFacets(transitions).at(-1)!;
    assert.match(firstDefer.entryId, /^xstate-defer-entry-/);

    actor.send({ type: 'REENTER' });
    // The old entry's record is released into the freshly re-entered page,
    // whose enabled SAVE handler runs once.
    assert.deepEqual(order, ['page:SAVE']);

    const release = releaseFacets(transitions).at(-1)!;
    assert.equal(release.recordId, firstDefer.recordId);
    assert.equal(release.entryId, firstDefer.entryId, 'release keeps the old entry identity');

    // The new entry handles a fresh SAVE directly; it does not replay the
    // old record a second time.
    actor.send({ type: 'SAVE' });
    assert.deepEqual(order, ['page:SAVE', 'page:SAVE']);
    actor.stop();
  });

  test('leaving and re-entering the same-named state uses a fresh bucket', () => {
    const order: string[] = [];
    const { transitions, inspect } = inspectTransitions();
    const machine = createMachine({
      id: 'reenter-name',
      initial: 'list',
      states: {
        list: {
          defer: ['SAVE'],
          on: { OPEN_DETAIL: { target: 'detail' } }
        },
        detail: {
          on: {
            BACK: { target: 'list' },
            SAVE: () => {
              order.push('detail:SAVE');
              return {};
            }
          }
        }
      }
    });
    const actor = createActor(machine, { inspect }).start();

    actor.send({ type: 'SAVE', n: 1 } as any); // record R1 in list entry A
    actor.send({ type: 'OPEN_DETAIL' }); // list exits -> R1 delivered to detail
    assert.deepEqual(order, ['detail:SAVE']);

    actor.send({ type: 'BACK' }); // list entry B
    actor.send({ type: 'SAVE', n: 2 } as any); // record R2 in list entry B
    actor.send({ type: 'OPEN_DETAIL' }); // list exits -> R2 delivered to detail
    assert.deepEqual(order, ['detail:SAVE', 'detail:SAVE']);

    const deferred = deferFacets(transitions);
    assert.equal(deferred.length, 2);
    assert.notEqual(deferred[0].recordId, deferred[1].recordId);
    assert.notEqual(deferred[0].entryId, deferred[1].entryId,
      're-entry must not attach the new stash to the old entry incarnation');

    const releases = releaseFacets(transitions);
    assert.equal(releases.length, 2);
    assert.equal(releases[0].recordId, deferred[0].recordId);
    assert.equal(releases[1].recordId, deferred[1].recordId);
    assert.equal(releases[0].entryId, deferred[0].entryId);
    assert.equal(releases[1].entryId, deferred[1].entryId);
    actor.stop();
  });
});

describe('parallel regions', () => {
  test('one region handles the event while another defers; release is scoped to the deferring region', () => {
    const aCalls: number[] = [];
    const bCalls: string[] = [];
    const { transitions, inspect } = inspectTransitions();
    const machine = createMachine({
      id: 'parallel',
      initial: 'work',
      states: {
        work: {
          type: 'parallel',
          states: {
            regionA: {
              initial: 'aIdle',
              states: {
                aIdle: {
                  on: {
                    SAVE: (args: any) => {
                      aCalls.push(args.event.n ?? 0);
                      return {};
                    }
                  }
                }
              }
            },
            regionB: {
              initial: 'editing',
              states: {
                editing: {
                  defer: ['SAVE'],
                  on: { FINISH_EDIT: { target: 'saved' } }
                },
                saved: {
                  on: {
                    SAVE: () => {
                      bCalls.push('b:saved-SAVE');
                      return {};
                    }
                  }
                }
              }
            }
          }
        }
      }
    });
    const actor = createActor(machine, { inspect }).start();

    const saveEvent: any = { type: 'SAVE', n: 7 };
    actor.send(saveEvent);

    assert.deepEqual(aCalls, [7], 'region A action executes for the original event');
    assert.deepEqual(bCalls, [], 'region B defers instead of acting');
    assert.deepEqual(actor.getSnapshot().value, {
      work: { regionA: 'aIdle', regionB: 'editing' }
    });

    const deferred = deferFacets(transitions);
    assert.equal(deferred.length, 1);
    assert.equal(deferred[0].ownerStateId, 'parallel.work.regionB.editing');
    assert.deepEqual(deferred[0].ownerPath, ['work', 'regionB', 'editing']);
    assert.equal(deferred[0].regionStateId, 'parallel.work.regionB');
    assert.deepEqual(deferred[0].regionPath, ['work', 'regionB']);

    actor.send({ type: 'FINISH_EDIT' });

    assert.deepEqual(bCalls, ['b:saved-SAVE'], 'release reaches only region B');
    assert.deepEqual(aCalls, [7], 'region A action is never executed a second time');
    assert.deepEqual(actor.getSnapshot().value, {
      work: { regionA: 'aIdle', regionB: 'saved' }
    });

    const releases = releaseFacets(transitions);
    assert.equal(releases.length, 1);
    assert.equal(releases[0].recordId, deferred[0].recordId);
    assert.deepEqual(releases[0].regionPath, ['work', 'regionB']);

    const releaseTransition = transitions.find((event) => event.deferredRelease)!;
    assert.equal(releaseTransition.event, saveEvent, 'original event object is correlated');
    assert.ok(
      releaseTransition.microsteps.every(
        (transition: any) => transition.source?.id?.startsWith('parallel.work.regionB')
      ),
      'scoped release selects transitions only inside region B'
    );
    assert.ok(
      releaseTransition.microsteps.some(
        (transition: any) => transition.source?.id === 'parallel.work.regionB.saved'
      )
    );
    actor.stop();
  });

  test('exiting the deferring region outer state releases to the subsequent configuration', () => {
    const aCalls = { count: 0 };
    const afterCalls: string[] = [];
    const { transitions, inspect } = inspectTransitions();
    const machine = createMachine({
      id: 'parallel-exit',
      initial: 'work',
      states: {
        work: {
          type: 'parallel',
          states: {
            regionA: {
              initial: 'aIdle',
              states: {
                aIdle: {
                  on: {
                    SAVE: () => {
                      aCalls.count += 1;
                      return {};
                    }
                  }
                }
              }
            },
            regionB: {
              // The outer region state itself owns the deferral.
              defer: ['SAVE'],
              initial: 'editing',
              states: {
                editing: {
                  on: { EXIT_B: { target: '#parallel-exit.afterWork' } }
                }
              }
            }
          }
        },
        afterWork: {
          on: {
            SAVE: () => {
              afterCalls.push('afterWork:SAVE');
              return {};
            }
          }
        }
      }
    });
    const actor = createActor(machine, { inspect }).start();

    actor.send({ type: 'SAVE' });
    assert.equal(aCalls.count, 1, 'region A handles the original event');
    const deferred = deferFacets(transitions);
    assert.equal(deferred.length, 1);
    assert.equal(deferred[0].ownerStateId, 'parallel-exit.work.regionB');
    assert.deepEqual(deferred[0].regionPath, ['work', 'regionB']);

    // Exiting region B's outer state tears down the whole parallel work and
    // lands on the subsequent page; the record is released there.
    actor.send({ type: 'EXIT_B' });
    assert.deepEqual(afterCalls, ['afterWork:SAVE']);
    assert.equal(aCalls.count, 1, 'exited region A does not re-run');
    assert.equal(actor.getSnapshot().value, 'afterWork');

    const releases = releaseFacets(transitions);
    assert.equal(releases.length, 1);
    assert.equal(releases[0].recordId, deferred[0].recordId);
    const releaseTransition = transitions.find((event) => event.deferredRelease)!;
    assert.ok(
      releaseTransition.microsteps.some(
        (transition: any) => transition.source?.id === 'parallel-exit.afterWork'
      ),
      'after the region exited, release is delivered to the replacement state'
    );
    actor.stop();
  });
});

describe('mechanism boundaries and stop', () => {
  test('internal raises, completion and error events never enter deferral', () => {
    const { transitions, inspect } = inspectTransitions();
    const machine = createMachine({
      id: 'boundaries',
      initial: 'page',
      states: {
        page: {
          defer: ['RAISED', 'SAVE'],
          on: {
            GO: (_args: any, enq: any) => {
              enq.raise({ type: 'RAISED', value: 1 });
              return { target: 'page' };
            }
          }
        }
      }
    });
    const actor = createActor(machine, { inspect }).start();

    actor.send({ type: 'GO' }); // RAISED is raised inside the macrostep
    actor.send({ type: 'xstate.done.state', stateId: 'boundaries.page' } as any);
    actor.send({
      type: 'xstate.error.actor',
      actorId: 'missing-child',
      error: new Error('boom')
    } as any);

    const deferred = deferFacets(transitions);
    assert.equal(deferred.length, 0, 'no event crossed into the deferral mechanism');
    assert.equal(coordinatorOf(actor)?.pendingCount ?? 0, 0);
    actor.stop();
  });

  test('stop voids every pending release record', () => {
    const { transitions, inspect } = inspectTransitions();
    const unhandled: string[] = [];
    const machine = createMachine({
      id: 'stop-case',
      initial: 'editor',
      states: {
        editor: { defer: ['SAVE', 'OPEN'] }
      }
    });
    const actor = createActor(machine, {
      inspect,
      onUnhandledEvent: (event) => unhandled.push(event.type)
    }).start();

    actor.send({ type: 'SAVE' });
    actor.send({ type: 'OPEN' });
    const coordinator = coordinatorOf(actor)!;
    assert.equal(coordinator.pendingCount, 2);
    assert.equal(deferFacets(transitions).length, 2);
    const transitionCountBeforeStop = transitions.length;

    actor.stop();

    assert.equal(coordinator.pendingCount, 0, 'buckets and pending releases are discarded');
    assert.equal(releaseFacets(transitions).length, 0, 'no release inspection after stop');
    assert.equal(transitions.length, transitionCountBeforeStop + 1,
      'only the stop transition is observed after the stashes');
    assert.deepEqual(unhandled, []);
    assert.equal(actor.getSnapshot().status, 'stopped');
  });
});

describe('page state example', () => {
  test('the checkout page stashes modal-time events and releases them to confirmation in order', () => {
    const trace: string[] = [];
    const { transitions, inspect } = inspectTransitions();
    const machine = createPageFlowMachine((line) => trace.push(line));
    const actor = createActor(machine, { inspect }).start();

    assert.ok(trace.includes('enter:checkout'));
    assert.ok(trace.includes('enter:checkout.form'));

    actor.send({ type: 'OPEN_PAYMENT_MODAL' });
    assert.ok(trace.includes('enter:checkout.paymentModal'));

    // Not suitable while the payment modal is active: stashed by the page.
    actor.send({ type: 'SAVE', draft: 'order-1' } as any);
    actor.send({ type: 'OPEN', destination: 'receipt' } as any);

    // Closing the modal returns to the form; the page entry (and its bucket)
    // is still alive, so the records are not released yet.
    actor.send({ type: 'CLOSE_PAYMENT_MODAL' });
    assert.ok(trace.filter((line) => line === 'enter:checkout.form').length >= 2);

    // A live SAVE in the form is handled immediately and never stashed.
    actor.send({ type: 'SAVE', draft: 'live' } as any);
    assert.ok(trace.includes('checkout.form:save(live)'));
    assert.ok(!trace.includes('checkout.form:save(order-1)'));

    actor.send({ type: 'OPEN_PAYMENT_MODAL' });
    actor.send({ type: 'SUBMIT_ORDER' });

    const saveIndex = trace.indexOf('confirmation:save(order-1)');
    const openIndex = trace.indexOf('confirmation:open(receipt)');
    assert.ok(saveIndex >= 0, 'stashed SAVE released to confirmation');
    assert.ok(openIndex >= 0, 'stashed OPEN released to confirmation');
    assert.ok(saveIndex < openIndex, 'release preserves arrival order');
    assert.ok(
      trace.indexOf('exit:checkout') < saveIndex,
      'release happens after the checkout page truly exits'
    );

    const deferred = deferFacets(transitions);
    const releases = releaseFacets(transitions);
    assert.ok(deferred.some((f) => f.eventType === 'SAVE' && f.ownerStateId === 'pageFlow.checkout'));
    assert.ok(deferred.some((f) => f.eventType === 'OPEN' && f.ownerStateId === 'pageFlow.checkout'));
    assert.equal(releases.length, 2);
    assert.equal(releases[0].eventType, 'SAVE');
    assert.equal(releases[1].eventType, 'OPEN');
    const saveDefer = deferred.find((f) => f.eventType === 'SAVE');
    assert.equal(releases[0].recordId, saveDefer.recordId);
    actor.stop();
  });
});

describe('JSON definition support', () => {
  test('defer survives machineFromJSON and drives the runtime', () => {
    const json = {
      id: 'json-defer',
      initial: 'page',
      states: {
        page: {
          defer: ['SAVE'],
          on: { CLOSE: { target: 'done' } }
        },
        done: {
          on: { SAVE: { target: 'saved' } }
        },
        saved: {}
      }
    };
    const machine = machineFromJSON(json as any);
    assert.deepEqual(machine.root.states.page.defer, ['SAVE']);

    const { transitions, inspect } = inspectTransitions();
    const actor = createActor(machine, { inspect }).start();
    actor.send({ type: 'SAVE' });
    assert.equal(actor.getSnapshot().value, 'page');
    assert.equal(deferFacets(transitions).length, 1);

    // CLOSE exits the page; its stashed SAVE is appended to the mailbox and
    // synchronously delivered to `done`, whose SAVE transition reaches `saved`.
    actor.send({ type: 'CLOSE' });
    assert.equal(actor.getSnapshot().value, 'saved');
    assert.equal(releaseFacets(transitions).length, 1);
    actor.stop();
  });
});
