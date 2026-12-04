import { createViewGroup, proxy } from '../.task-build/runtime.mjs'

const tick = () => new Promise((resolve) => setTimeout(resolve, 0))

export const cases = [
  {
    group: 'publication',
    name: 'publishes one consistent round when a listener writes',
    async run(check) {
      const a = proxy({ n: 1 })
      const b = proxy({ m: 10 })
      const group = createViewGroup([a, b])
      const sumView = group.view(([x, y]) => x.n + y.m)
      const doubleView = group.view(([x]) => x.n * 2)
      const readsBySecondView = []
      sumView.subscribe(() => {
        // writing to a source during delivery schedules the next round
        b.m = 20
        // an explicit flush must not publish nested either
        group.flush()
      })
      doubleView.subscribe(() => {
        // a later listener still reads this round's published results
        readsBySecondView.push(sumView.getSnapshot())
      })
      a.n = 2
      await tick()
      await tick()
      check.deepEqual(readsBySecondView, [12])
      check.equal(sumView.getSnapshot(), 22)
      check.equal(doubleView.getSnapshot(), 4)
      group.dispose()
    },
  },
  {
    group: 'publication',
    name: 'dedupes shared roots and stops tracking replaced subtrees',
    async run(check) {
      const shared = proxy({ v: 1 })
      const root = proxy({ left: shared, right: shared })
      // the same proxy may appear more than once in the roots array
      const group = createViewGroup([root, root])
      let calls = 0
      const view = group.view(([first, second]) => {
        check.equal(first, second)
        return first.left.v + first.right.v + second.left.v
      })
      view.subscribe(() => {
        calls += 1
      })
      check.equal(view.getSnapshot(), 3)
      shared.v = 2
      await tick()
      check.equal(view.getSnapshot(), 6)
      check.equal(calls, 1) // the shared sub-proxy notifies only once
      root.left = { v: 10 }
      await tick()
      check.equal(view.getSnapshot(), 22)
      check.equal(calls, 2)
      root.right = { v: 20 }
      await tick()
      check.equal(view.getSnapshot(), 40)
      check.equal(calls, 3)
      const callsBeforeDetach = calls
      shared.v = 99 // the detached subtree must not notify anymore
      await tick()
      check.equal(calls, callsBeforeDetach)
      check.equal(view.getSnapshot(), 40)
      group.dispose()
    },
  },
  {
    group: 'publication',
    name: 'failed round publishes nothing and recovers afterwards',
    async run(check) {
      const state = proxy({ n: 1 })
      const errors = []
      const group = createViewGroup([state], {
        onError: (error) => {
          errors.push(error)
        },
      })
      let fail = false
      const viewA = group.view(([s]) => {
        if (fail) {
          throw new Error('select failed')
        }
        return s.n
      })
      const viewB = group.view(([s]) => s.n * 10)
      state.n = 2
      await tick()
      check.equal(viewA.getSnapshot(), 2)
      check.equal(viewB.getSnapshot(), 20)
      fail = true
      state.n = 3
      await tick()
      check.equal(errors.length, 1)
      check.equal(viewA.getSnapshot(), 2) // the whole round was discarded
      check.equal(viewB.getSnapshot(), 20)
      await tick()
      check.equal(errors.length, 1) // no error retry loop
      let threw = false
      try {
        group.flush() // an explicit flush retries and rethrows
      } catch {
        threw = true
      }
      check.ok(threw)
      check.equal(viewB.getSnapshot(), 20)
      fail = false
      state.n = 4
      await tick()
      check.equal(viewA.getSnapshot(), 4)
      check.equal(viewB.getSnapshot(), 40)
      check.equal(errors.length, 1)
      group.dispose()
      // an onError that throws must not break the group
      const state2 = proxy({ n: 1 })
      const group2 = createViewGroup([state2], {
        onError: () => {
          throw new Error('secondary')
        },
      })
      let fail2 = false
      const view2 = group2.view(([s]) => {
        if (fail2) {
          throw new Error('boom')
        }
        return s.n
      })
      fail2 = true
      state2.n = 2
      await tick()
      check.equal(view2.getSnapshot(), 1)
      group2.dispose()
      // without onError the error is reported via console.error
      const state3 = proxy({ n: 1 })
      const group3 = createViewGroup([state3])
      let fail3 = false
      const view3 = group3.view(([s]) => {
        if (fail3) {
          throw new Error('boom3')
        }
        return s.n
      })
      const reported = []
      const originalError = console.error
      console.error = (...args) => {
        reported.push(args)
      }
      try {
        fail3 = true
        state3.n = 5
        await tick()
        check.equal(reported.length, 1)
        check.equal(view3.getSnapshot(), 1)
      } finally {
        console.error = originalError
      }
      group3.dispose()
    },
  },
  {
    group: 'publication',
    name: 'continues delivery when a notify callback throws',
    async run(check) {
      const state = proxy({ n: 1 })
      const errors = []
      const group = createViewGroup([state], {
        onError: (error) => {
          errors.push(error)
        },
      })
      const viewA = group.view(([s]) => s.n)
      const viewB = group.view(([s]) => s.n * 2)
      const order = []
      viewA.subscribe(() => {
        order.push('first')
        throw new Error('notify failed')
      })
      viewB.subscribe(() => {
        order.push('second')
      })
      state.n = 2
      await tick()
      check.deepEqual(order, ['first', 'second'])
      check.equal(errors.length, 1)
      check.equal(viewA.getSnapshot(), 2) // the round was already published
      check.equal(viewB.getSnapshot(), 4)
      group.dispose()
    },
  },
  {
    group: 'holding',
    name: 'nested holds publish once after the last release',
    async run(check) {
      const state = proxy({ n: 1 })
      const group = createViewGroup([state])
      const view = group.view(([s]) => s.n)
      let calls = 0
      view.subscribe(() => {
        calls += 1
      })
      const release1 = group.hold()
      const release2 = group.hold()
      state.n = 2
      group.flush() // only marks while held
      await tick()
      check.equal(view.getSnapshot(), 1)
      check.equal(calls, 0)
      release1()
      await tick()
      check.equal(view.getSnapshot(), 1) // the second hold is still active
      check.equal(calls, 0)
      state.n = 3
      release2()
      release2() // releases are idempotent
      group.flush()
      check.equal(view.getSnapshot(), 3) // jumps straight to the latest state
      check.equal(calls, 1)
      release1()
      await tick()
      check.equal(view.getSnapshot(), 3)
      check.equal(calls, 1)
      group.dispose()
    },
  },
  {
    group: 'lifecycle',
    name: 'stops pending notifications when disposed during delivery',
    async run(check) {
      const state = proxy({ n: 1 })
      const group = createViewGroup([state])
      const events = []
      const viewA = group.view(([s]) => s.n)
      const viewB = group.view(([s]) => s.n * 2)
      viewA.subscribe(() => {
        events.push(`A${viewA.getSnapshot()}`)
        viewB.dispose() // stops viewB's pending notification
      })
      viewB.subscribe(() => {
        events.push(`B${viewB.getSnapshot()}`)
      })
      state.n = 2
      await tick()
      check.deepEqual(events, ['A2'])
      check.equal(viewB.getSnapshot(), 4) // keeps its last published value
      const noopUnsubscribe = viewB.subscribe(() => {
        events.push('B-late')
      })
      check.equal(typeof noopUnsubscribe, 'function')
      noopUnsubscribe()
      state.n = 3
      await tick()
      check.deepEqual(events, ['A2', 'A3'])
      group.dispose()
      // disposing the whole group stops the rest of the delivery
      const state2 = proxy({ n: 1 })
      const group2 = createViewGroup([state2])
      const log = []
      const first = group2.view(([s]) => s.n)
      const second = group2.view(([s]) => s.n * 100)
      first.subscribe(() => {
        log.push('first')
        group2.dispose()
      })
      second.subscribe(() => {
        log.push('second')
      })
      state2.n = 5
      await tick()
      check.deepEqual(log, ['first'])
      check.equal(first.getSnapshot(), 5) // the last published value is kept
      let threw = false
      try {
        group2.view(([s]) => s.n)
      } catch {
        threw = true
      }
      check.ok(threw)
      threw = false
      try {
        group2.hold()
      } catch {
        threw = true
      }
      check.ok(threw)
      // a release created before dispose is a no-op
      const state3 = proxy({ n: 1 })
      const group3 = createViewGroup([state3])
      const release = group3.hold()
      group3.dispose()
      release()
      release()
      check.ok(true)
      // disposing one group does not affect another group on the same proxy
      const sharedState = proxy({ n: 1 })
      const groupA = createViewGroup([sharedState])
      const groupB = createViewGroup([sharedState])
      const viewX = groupA.view(([s]) => s.n)
      const viewY = groupB.view(([s]) => s.n * 2)
      groupA.dispose()
      sharedState.n = 7
      await tick()
      check.equal(viewX.getSnapshot(), 1)
      check.equal(viewY.getSnapshot(), 14)
      groupB.dispose()
    },
  },
  {
    group: 'lifecycle',
    name: 'initializes views created during delivery from published state',
    async run(check) {
      const state = proxy({ n: 1 })
      const group = createViewGroup([state])
      const events = []
      const trigger = group.view(([s]) => s.n)
      let lateView
      trigger.subscribe(() => {
        if (!lateView) {
          lateView = group.view(([s]) => s.n * 10)
          events.push(['created', lateView.getSnapshot()])
          lateView.subscribe(() => {
            events.push(['notified', lateView.getSnapshot()])
          })
        }
      })
      state.n = 2
      await tick()
      // initialized with the current round's result, notified from the next one
      check.deepEqual(events, [['created', 20]])
      state.n = 3
      await tick()
      check.deepEqual(events, [
        ['created', 20],
        ['notified', 30],
      ])
      group.dispose()
    },
  },
]
