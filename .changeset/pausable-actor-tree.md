---
'xstate': minor
---

Add pausable actor trees with `actor.pause()` / `actor.resume()`.

Pausing an actor retains its snapshot, child actors and registered delayed
transitions: its timers are disarmed and re-armed with their remaining
durations on resume, so logical time does not advance while paused. Pausing
a parent covers the whole descendant tree; a child that paused itself stays
paused when the parent resumes. Events sent while paused are buffered in a
bounded FIFO (configurable via `pauseQueueLimit`, or `pause({ queueLimit })`)
and drained in arrival order on resume before suspended timers re-enter
scheduling. Overflow is reported via `PauseQueueOverflowError`, the
`onPauseQueueOverflow` option / `actor.onQueueOverflow(...)` listeners and
the `onRejectedEvent` channel (`reason: 'pauseQueueOverflow'`); with no
handler the `send` call throws. Stopping a paused parent tears down the
whole tree and discards all pending resume work. Non-paused actors keep the
existing behavior.

```ts
const clock = new SimulatedClock();
const actor = createActor(machine, { clock, pauseQueueLimit: 100 }).start();

actor.pause();
clock.increment(60_000); // logical time of the paused tree does not move
actor.send({ type: 'later' }); // buffered in the FIFO
actor.resume(); // queued events drain first; timers continue with remaining time
```
