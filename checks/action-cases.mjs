import {
  atom,
  batch,
  cleanStores,
  computed,
  deepMap,
  map,
  onAction,
  onNotify,
  onSet,
  runAction
} from '../index.js'

export const cases = [
  {
    group: 'attribution',
    name: 'attributes atom, map, deepMap and mounted computed writes',
    run(check) {
      let base = atom(1)
      let panel = map({ theme: 'light' })
      let layout = deepMap({ zoom: { level: 1 } })
      let doubled = computed(base, value => value * 2)
      let unbindView = doubled.listen(() => {})
      let events = []
      let stop = onAction(record => events.push(record))

      let result = runAction('configure-panel', () => {
        base.set(2)
        panel.setKey('theme', 'dark')
        layout.setKey('zoom.level', 3)
        return 'done'
      })

      stop()
      unbindView()

      check.equal(result, 'done')
      check.equal(events.length, 1)
      let record = events[0]
      check.equal(record.status, 'returned')
      check.deepEqual(
        record.changes.map(change => change.store),
        [base, doubled, panel, layout]
      )
      check.deepEqual(
        record.changes.map(change => [change.before, change.after]),
        [
          [1, 2],
          [2, 4],
          [{ theme: 'light' }, { theme: 'dark' }],
          [{ zoom: { level: 1 } }, { zoom: { level: 3 } }]
        ]
      )
      check.deepEqual(
        record.changes.map(change => change.causes),
        [[record.id], [record.id], [record.id], [record.id]]
      )

      cleanStores(base, panel, layout, doubled)
    }
  },
  {
    group: 'attribution',
    name: 'shared listener joins two independent actions in one batch',
    run(check) {
      let first = atom(0)
      let second = atom(0)
      let derived = atom(0)
      let shared = () => {
        derived.set(derived.get() + 1)
      }
      let unbindFirst = first.listen(shared)
      let unbindSecond = second.listen(shared)
      let events = []
      let stop = onAction(record => events.push(record))

      batch(() => {
        runAction('first-action', () => first.set(1))
        runAction('second-action', () => second.set(2))
      })

      stop()
      unbindFirst()
      unbindSecond()

      check.equal(events.length, 2)
      check.deepEqual(
        events.map(record => record.label),
        ['first-action', 'second-action']
      )
      let causes = events.map(record => record.id).sort((a, b) => a - b)
      for (let record of events) {
        let change = record.changes.find(item => item.store === derived)
        check.ok(change, 'derived change must be present')
        check.deepEqual(change.causes, causes)
      }

      cleanStores(first, second, derived)
    }
  },
  {
    group: 'attribution',
    name: 'aborted writes are dropped while blocked notifications keep the write',
    run(check) {
      let guarded = map({ score: 1 })
      let unbindSet = onSet(guarded, ({ abort, newValue }) => {
        if (newValue.score < 0) abort()
      })
      let quiet = map({ score: 1 })
      let notified = 0
      let unbindListener = quiet.listen(() => {
        notified += 1
      })
      let unbindNotify = onNotify(quiet, ({ abort }) => abort())

      let events = []
      let stop = onAction(record => events.push(record))

      runAction('aborted-set', () => guarded.setKey('score', -1))
      runAction('blocked-notify', () => quiet.setKey('score', 5))

      stop()
      unbindSet()
      unbindListener()
      unbindNotify()

      check.equal(events.length, 2)
      check.equal(events[0].changes.length, 0)
      check.equal(events[1].changes.length, 1)
      check.equal(guarded.get().score, 1)
      check.equal(notified, 0)
      check.deepEqual(
        [events[1].changes[0].before, events[1].changes[0].after],
        [{ score: 1 }, { score: 5 }]
      )
      check.deepEqual(events[1].changes[0].causes, [events[1].id])

      cleanStores(guarded, quiet)
    }
  },
  {
    group: 'queue',
    name: 'settles after the outer batch drains even if runAction returned first',
    run(check) {
      let zoom = atom(1)
      let doubled = computed(zoom, value => value * 2)
      let unbindView = doubled.listen(() => {})
      let events = []
      let stop = onAction(record => events.push(record))

      batch(() => {
        let returned
        runAction('zoom-in', () => {
          zoom.set(2)
          zoom.set(3)
          returned = zoom.get()
        })
        check.equal(returned, 3)
        check.equal(events.length, 0, 'must wait for the batch to drain')
      })

      stop()
      unbindView()

      check.equal(events.length, 1)
      check.deepEqual(
        events[0].changes.map(change => change.store),
        [zoom, doubled]
      )
      check.deepEqual(
        events[0].changes.map(change => [change.before, change.after]),
        [
          [1, 3],
          [2, 6]
        ]
      )

      cleanStores(zoom, doubled)
    }
  },
  {
    group: 'queue',
    name: 'nested runAction calls produce one record with the outer label',
    run(check) {
      let value = atom(0)
      let events = []
      let stop = onAction(record => events.push(record))

      runAction('outer', () => {
        value.set(1)
        runAction('inner', () => value.set(2))
        value.set(3)
      })

      stop()
      check.equal(events.length, 1)
      check.equal(events[0].label, 'outer')
      check.deepEqual(events[0].changes.map(change => [change.before, change.after]), [
        [0, 3]
      ])
      check.deepEqual(events[0].changes[0].causes, [events[0].id])

      cleanStores(value)
    }
  },
  {
    group: 'queue',
    name: 'delivers completed records in creation order as a fixed round',
    run(check) {
      let first = atom(0)
      let second = atom(0)
      let order = []
      let observations = []
      let stop = onAction(record => {
        order.push(record.label)
        observations.push(record.changes.map(change => change.after))
      })

      batch(() => {
        runAction('created-first', () => first.set(1))
        runAction('created-second', () => second.set(2))
      })

      stop()
      check.deepEqual(order, ['created-first', 'created-second'])
      check.deepEqual(observations, [[1], [2]])
      check.ok(observations.length >= 2)

      cleanStores(first, second)
    }
  },
  {
    group: 'lifecycle',
    name: 'keeps the original error and records the next action',
    run(check) {
      let value = atom(0)
      let failure = new Error('write failed')
      let events = []
      let caught
      let stop = onAction(record => events.push(record))

      try {
        runAction('failing', () => {
          value.set(1)
          throw failure
        })
      } catch (error) {
        caught = error
      }

      runAction('recovering', () => value.set(2))
      stop()

      check.equal(caught, failure)
      check.equal(events.length, 2)
      check.equal(events[0].status, 'threw')
      check.equal(events[0].error, failure)
      check.deepEqual(events[0].changes.map(change => change.after), [1])
      check.equal(events[1].status, 'returned')
      check.deepEqual(events[1].changes.map(change => [change.before, change.after]), [
        [1, 2]
      ])
      check.ok(events[0].id !== events[1].id)

      cleanStores(value)
    }
  },
  {
    group: 'lifecycle',
    name: 'observer unbinding stops remaining delivery and reentry starts a new round',
    run(check) {
      let value = atom(0)
      let rounds = []
      let returnValue
      let stopSecond
      let stopThird
      let stopFirst = onAction(record => {
        rounds.push({
          changes: record.changes.map(change => [change.before, change.after]),
          label: record.label,
          observer: 'first'
        })
        if (record.label === 'first-action') {
          stopThird()
          returnValue = runAction('from-observer', () => {
            value.set(2)
            return 5
          })
        }
      })
      stopSecond = onAction(record => {
        rounds.push({ label: record.label, observer: 'second' })
      })
      stopThird = onAction(record => {
        rounds.push({ label: record.label, observer: 'third' })
      })

      runAction('first-action', () => value.set(1))

      stopFirst()
      stopSecond()
      stopThird()

      check.equal(returnValue, 5)
      check.deepEqual(rounds, [
        {
          changes: [[0, 1]],
          label: 'first-action',
          observer: 'first'
        },
        { label: 'first-action', observer: 'second' },
        { changes: [[1, 2]], label: 'from-observer', observer: 'first' },
        { label: 'from-observer', observer: 'second' }
      ])
      check.equal(rounds.filter(entry => entry.observer === 'third').length, 0)
      check.equal(stopFirst(), undefined)
      check.equal(stopFirst(), undefined, 'unbind is idempotent')

      cleanStores(value)
    }
  },
  {
    group: 'lifecycle',
    name: 'a new observer starts from the next round',
    run(check) {
      let value = atom(0)
      let seen = []
      let late = []
      let stopLate
      let stop = onAction(record => {
        seen.push(record.label)
        if (record.label === 'first-action') {
          stopLate = onAction(next => late.push(next.label))
        }
      })

      runAction('first-action', () => value.set(1))
      check.deepEqual(seen, ['first-action'])
      check.deepEqual(late, [], 'must not receive the settled round')

      runAction('next-action', () => value.set(2))
      check.deepEqual(late, ['next-action'])
      check.deepEqual(seen, ['first-action', 'next-action'])

      stop()
      stopLate()
      cleanStores(value)
    }
  },
  {
    group: 'lifecycle',
    name: 'isolates observer errors and rejects thenables without losing writes',
    run(check) {
      let value = atom(0)
      let errors = []
      let labels = []
      let stopBad = onAction(
        () => {
          throw new Error('observer failed')
        },
        {
          onError: error => {
            errors.push(error.message)
            throw new Error('handler failed')
          }
        }
      )
      let stopSilent = onAction(() => {
        throw new Error('ignored')
      })
      let stopGood = onAction(record => labels.push(record.label))

      let returned = runAction('keeps-result', () => {
        value.set(1)
        return 42
      })

      let thrown
      try {
        runAction('returns-thenable', () => {
          value.set(2)
          return Promise.resolve(3)
        })
      } catch (error) {
        thrown = error
      }

      runAction('after-errors', () => value.set(4))

      stopBad()
      stopSilent()
      stopGood()

      check.equal(returned, 42)
      check.deepEqual(errors, [
        'observer failed',
        'observer failed',
        'observer failed'
      ])
      check.deepEqual(labels, [
        'keeps-result',
        'returns-thenable',
        'after-errors'
      ])
      check.ok(thrown instanceof TypeError)
      check.equal(value.get(), 4)
      check.equal(labels.length, 3, 'errors must not stall the next round')

      cleanStores(value)
    }
  }
]
