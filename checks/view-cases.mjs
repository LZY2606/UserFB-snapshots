import { createViewGroup, proxy, ref } from '../.task-build/runtime.mjs'

const tick = () => new Promise((resolve) => setTimeout(resolve, 0))

const makeGroup = (roots, options) => createViewGroup(roots, options)

export const cases = [
  {
    group: 'publication',
    name: 'listener writes are deferred and later views read this round',
    async run(check) {
      const state = proxy({ a: 1, b: 10 })
      const group = makeGroup([state])
      const viewA = group.view(([s]) => s.a * 100)
      const viewB = group.view(([s]) => s.a + s.b)
      const seenByB = []
      let flushInside = null

      let notifyA = 0
      const stopA = viewA.subscribe(() => {
        notifyA += 1
        // Reading another view from the first listener must observe this
        // round's already published result, not a half-updated value.
        seenByB.push(viewB.getSnapshot())
        // A callback write schedules the next round and cannot nest a
        // publication, even when flush() is called from the callback.
        state.b = 20
        group.flush()
        flushInside = viewB.getSnapshot()
      })
      let notifyB = 0
      const stopB = viewB.subscribe(() => {
        notifyB += 1
      })

      check.equal(viewA.getSnapshot(), 100)
      check.equal(viewB.getSnapshot(), 11)
      state.a = 2
      // A microtask lands between the first round and the round scheduled by
      // the callback write, so the first round can be observed in isolation.
      await Promise.resolve()

      check.equal(seenByB[0], 12)
      check.equal(notifyB, 1)
      check.equal(flushInside, 12)
      check.equal(notifyA, 1)

      // The write made from the callback is picked up by the next round.
      await Promise.resolve()
      check.equal(viewB.getSnapshot(), 22)
      check.equal(notifyB, 2)
      check.equal(viewA.getSnapshot(), 200)

      stopA()
      stopB()
      group.dispose()
    },
  },
  {
    group: 'publication',
    name: 'shared roots and subtree replacement cannot duplicate notifications',
    async run(check) {
      const sharedChild = proxy({ value: 1 })
      const leftChild = proxy({ value: 1 })
      const rightChild = proxy({ value: 1 })
      const left = proxy({ shared: sharedChild, child: leftChild })
      const right = proxy({ shared: sharedChild, child: rightChild })
      const twice = proxy({ n: 1 })

      // Two roots observe the same sub-proxy, and the same root is listed
      // twice: all of it must still produce one publication per round.
      const group = makeGroup([left, right, twice, twice])
      const both = group.view(([l, r]) => l.shared.value + r.shared.value)
      const owned = group.view(([l, r]) => l.child.value + r.child.value)
      const countView = group.view(([, , , s]) => s.n)
      let notifications = 0
      const stopBoth = both.subscribe(() => {
        notifications += 1
      })
      const stopOwned = owned.subscribe(() => {})
      const stopCount = countView.subscribe(() => {})

      sharedChild.value = 2
      await tick()
      check.equal(notifications, 1)
      check.equal(both.getSnapshot(), 4)

      // Replacing a subtree detaches the old one; later writes to the old
      // proxy must not affect the published view.
      left.child = { value: 100 }
      await tick()
      check.equal(owned.getSnapshot(), 101)
      check.equal(notifications, 1)

      leftChild.value = 99
      await tick()
      check.equal(owned.getSnapshot(), 101)
      check.equal(notifications, 1)

      check.deepEqual(
        [both.getSnapshot(), owned.getSnapshot(), countView.getSnapshot()],
        [4, 101, 1],
      )

      stopBoth()
      stopOwned()
      stopCount()
      group.dispose()
    },
  },
  {
    group: 'holding',
    name: 'nested holds keep the old result until the last release',
    async run(check) {
      const state = proxy({ n: 0 })
      const group = makeGroup([state])
      const view = group.view(([s]) => s.n)
      let notifications = 0
      const stop = view.subscribe(() => {
        notifications += 1
      })

      const releaseOuter = group.hold()
      const releaseInner = group.hold()
      state.n = 1
      await tick()
      check.equal(view.getSnapshot(), 0)
      check.equal(notifications, 0)

      // flush while paused only marks work; it must not publish.
      group.flush()
      group.flush()
      check.equal(view.getSnapshot(), 0)
      check.equal(notifications, 0)

      state.n = 2
      await tick()
      check.equal(view.getSnapshot(), 0)

      releaseInner()
      releaseInner() // idempotent
      await tick()
      check.equal(view.getSnapshot(), 0)
      check.equal(notifications, 0)

      releaseOuter()
      releaseOuter() // idempotent
      await tick()
      // The final release skips straight to the latest state.
      check.equal(view.getSnapshot(), 2)
      check.equal(notifications, 1)

      stop()
      group.dispose()
    },
  },
  {
    group: 'holding',
    name: 'failed round keeps old values and recovers on the next change',
    async run(check) {
      const state = proxy({ n: 0 })
      const errors = []
      const group = makeGroup([state], {
        onError: (error) => errors.push(error),
      })
      let notifyA = 0
      let notifyB = 0
      const bad = group.view(([s]) => {
        if (s.n === 2) {
          throw new Error('bad round')
        }
        return s.n
      })
      const healthy = group.view(([s]) => s.n * 10)
      bad.subscribe(() => {
        notifyA += 1
      })
      healthy.subscribe(() => {
        notifyB += 1
      })

      state.n = 1
      await tick()
      check.equal(bad.getSnapshot(), 1)
      check.equal(healthy.getSnapshot(), 10)

      // A failing selector must publish nothing for the whole round.
      state.n = 2
      await tick()
      check.equal(errors.length, 1)
      check.equal(errors[0].message, 'bad round')
      check.equal(bad.getSnapshot(), 1)
      check.equal(healthy.getSnapshot(), 10)
      check.equal(notifyA, 1)
      check.equal(notifyB, 1)

      // An explicit flush throws the original error synchronously.
      let thrown = null
      try {
        group.flush()
      } catch (error) {
        thrown = error
      }
      check.ok(thrown instanceof Error)
      check.equal(thrown && thrown.message, 'bad round')
      check.equal(bad.getSnapshot(), 1)

      // A new source change retries and recovers.
      state.n = 3
      await tick()
      check.equal(bad.getSnapshot(), 3)
      check.equal(healthy.getSnapshot(), 30)
      check.equal(errors.length, 1)

      group.dispose()
    },
  },
  {
    group: 'lifecycle',
    name: 'disposing a view during delivery stops its pending notification',
    async run(check) {
      const state = proxy({ n: 1 })
      const group = makeGroup([state])
      const first = group.view(([s]) => s.n * 10)
      const second = group.view(([s]) => s.n * 20)
      const reads = []
      let secondNotified = 0
      const stopFirst = first.subscribe(() => {
        reads.push(second.getSnapshot())
        second.dispose()
      })
      second.subscribe(() => {
        secondNotified += 1
      })

      state.n = 2
      await tick()
      check.equal(secondNotified, 0)
      check.equal(reads[0], 40)
      check.equal(first.getSnapshot(), 20)
      // A disposed view keeps its last published snapshot.
      check.equal(second.getSnapshot(), 40)
      // subscribe on a disposed view returns an inert unbind.
      const unbind = second.subscribe(() => {})
      check.equal(typeof unbind, 'function')
      check.equal(unbind(), undefined)

      stopFirst()
      group.dispose()
    },
  },
  {
    group: 'lifecycle',
    name: 'group disposal is final and isolated from other groups',
    async run(check) {
      const state = proxy({ n: 1 })
      const groupA = makeGroup([state])
      const groupB = makeGroup([state])
      const viewA = groupA.view(([s]) => s.n)
      const viewB = groupB.view(([s]) => s.n)
      let notifyB = 0
      viewB.subscribe(() => {
        notifyB += 1
      })

      const releaseA = groupA.hold()
      groupA.dispose()
      releaseA() // a stale release after disposal is a no-op
      check.equal(viewA.getSnapshot(), 1)
      check.equal(viewB.getSnapshot(), 1)

      state.n = 5
      await tick()
      // Disposing group A must not disturb group B observing the same proxy.
      check.equal(viewB.getSnapshot(), 5)
      check.equal(notifyB, 1)
      check.equal(viewA.getSnapshot(), 1)

      let viewThrows = null
      try {
        groupA.view(([s]) => s.n)
      } catch (error) {
        viewThrows = error
      }
      check.ok(viewThrows instanceof Error)

      let holdThrows = null
      try {
        groupA.hold()
      } catch (error) {
        holdThrows = error
      }
      check.ok(holdThrows instanceof Error)
      check.equal(viewB.getSnapshot(), 5)

      groupB.dispose()
    },
  },
]
