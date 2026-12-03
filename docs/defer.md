---
title: Deferred events (`defer`)
description: Stash external events that a page state cannot handle yet, then re-deliver them in order after the owning state exits — with per-entry identity, parallel-region scoping and inspection correlation.
---

# Deferred events

A page (or any state) sometimes receives events it cannot process in its current
mode — for example `SAVE` while a payment modal is open, or `OPEN` while a
transient loading state is active. The `defer` state config declares the
external event types that should be **stashed instead of reported as
unhandled**, and released to the states that follow once the owning state
truly exits.

```ts
const machine = createMachine({
  id: 'checkout',
  initial: 'page',
  states: {
    page: {
      // Only these external event types are deferred by this state entry.
      defer: ['SAVE', 'OPEN'],
      initial: 'form',
      states: {
        form: {
          on: {
            OPEN_MODAL: { target: 'modal' },
            SAVE: (args) => { /* handle now */ return {}; }
          }
        },
        modal: {
          on: { CLOSE_MODAL: { target: 'form' } }
        }
      },
      on: { LEAVE_PAGE: { target: 'donePage' } }
    },
    donePage: {
      on: {
        SAVE: (args) => { /* receives the released SAVE */ return {}; },
        OPEN: (args) => { /* receives the released OPEN */ return {}; }
      }
    }
  }
});
```

## Semantics

- **Only unhandled events are stashed.** Transition selection runs exactly as
  usual first. An event is captured only for an active branch whose leaf-to-
  ancestor chain has no enabled transition for it. If a transition handles
  the event in any branch (including a parallel sibling region), that
  transition and its actions run normally.
- **The innermost declaring state owns the record.** Along an active hierarchy,
  the closest state (leaf upward) whose `defer` list contains the event type
  owns the stash. Inner and outer states may declare the same event; the
  inner entry wins while it is active.
- **Records belong to a state entry, not a state name.** Each entry incarnation
  has its own bucket and id. A self-transition that exits and re-enters the
  same state releases the old entry's records; re-entering a same-named state
  later never inherits or re-takes old records.
- **Release is ordered and mailbox-shaped.** When the owning state truly exits
  (including an exit-and-reenter inside one macrostep), its records are
  appended to the tail of the actor's mailbox in arrival order. Events already
  queued in the mailbox (for example an event sent by the exiting transition's
  actions) are processed first.
- **Parallel regions are scoped.** When the event was stashed in one parallel
  region while another region handled it, the release is selected only within
  the deferring region (the child of the nearest parallel ancestor containing
  the owner). The handling region's actions never run a second time. If the
  release region has already exited, the event is delivered through normal
  global selection to the configuration that replaced it.
- **This is not an actor pause switch.** Other events, regions and transitions
  keep processing with the unchanged synchronous macrostep behavior. Machines
  without any `defer` declaration take no deferral path.
- **Exclusions.** Internal `enq.raise` events (processed inside the macrostep),
  `xstate.done.*` / `xstate.error.*` completion and error events, and
  `xstate.timer` / `xstate.stop` controls never enter the mechanism.
  `actor.stop()` discards every pending record.

A released event that the new configuration still cannot handle and that a
new active declarer owns is stashed again; the inspection facets link the new
record to the released one via `sourceRecordId`.

## Inspection

`@xstate.transition` events carry two optional facets:

- `deferred: DeferralInspectionFacet[]` on the transition that stashed an
  event. Each facet has `recordId`, `entryId`, `eventType`,
  `ownerStateId`/`ownerPath` (the owning entry) and
  `regionStateId`/`regionPath` (the release region).
- `deferredRelease: DeferredReleaseInspectionFacet` on the transition that
  processed a re-delivered record. It carries the same `recordId` and region
  identity, so the original event (the inspection event's `event` /
  `eventType`, kept by reference) can be correlated with the release region.

```ts
const actor = createActor(machine, {
  inspect(event) {
    if (event.type === '@xstate.transition') {
      if (event.deferred) console.log('stashed', event.deferred);
      if (event.deferredRelease) {
        console.log('released', event.event.type, event.deferredRelease.regionPath);
      }
    }
  }
});
```

The runnable page-flow example lives at `task_support/pageStateExample.ts`, and
the manual-order regression matrix at `task_support/feature.test.ts`.
