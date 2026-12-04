import { deepMap } from '../deep-map/index.js'

function paths(entries) {
  return entries.map(entry => entry.path)
}

function changes(entries) {
  return entries.map(entry => [entry.path, entry.oldValue, entry.value])
}

export default async ({ assert, check }) => {
  // --- Invalid patterns are rejected before any listener is mounted ---
  {
    let $store = deepMap({ a: { b: 1 } })
    let invalid = [
      '',
      '.a',
      'a.',
      'a..b',
      '**',
      'a.**',
      'a*b',
      '*a',
      'a\\',
      'a\\x.b'
    ]
    for (let pattern of invalid) {
      assert.throws(
        () => $store.listenPaths(pattern, () => {}),
        /listenPaths/,
        `pattern ${JSON.stringify(pattern)} must be rejected`
      )
    }
    assert.equal($store.lc, 0, 'rejected patterns must not mount a listener')
  }

  // --- Escaped keys: `\.` and `\*` match literal dots and stars ---
  {
    let $store = deepMap({ 'a.b': { '*': 1, plain: 2 } })
    let diffs = []
    let starDiffs = []
    $store.listenPaths('a\\.b.*', diff => diffs.push(diff))
    $store.listenPaths('a\\.b.\\*', diff => starDiffs.push(diff))
    assert.deepEqual(paths(diffs[0].added), ['a\\.b.\\*', 'a\\.b.plain'])
    assert.deepEqual(
      diffs[0].added.map(entry => entry.value),
      [1, 2]
    )
    assert.deepEqual(paths(starDiffs[0].added), ['a\\.b.\\*'])
    $store.set({ 'a.b': { '*': 5, plain: 2 } })
    assert.deepEqual(changes(diffs[1].changed), [['a\\.b.\\*', 1, 5]])
    assert.equal(diffs[1].added.length + diffs[1].removed.length, 0)
    assert.deepEqual(changes(starDiffs[1].changed), [['a\\.b.\\*', 1, 5]])
  }

  // --- Sparse arrays: holes are missing, explicit undefined is present ---
  {
    let sparse = []
    sparse[1] = { price: 7 }
    sparse[3] = { price: undefined }
    let $store = deepMap({ list: sparse })
    let diffs = []
    $store.listenPaths('list.*.price', diff => diffs.push(diff))
    assert.deepEqual(paths(diffs[0].added), ['list.1.price', 'list.3.price'])
    assert.equal(diffs[0].added[0].value, 7)
    // A key holding explicit `undefined` is still a match
    assert.ok('value' in diffs[0].added[1])
    assert.strictEqual(diffs[0].added[1].value, undefined)

    $store.setKey('list[0].price', 5)
    assert.deepEqual(paths(diffs[1].added), ['list.0.price'])
    assert.equal(diffs[1].added[0].value, 5)

    // Removing a leaf that held explicit undefined reports it in removed
    $store.setKey('list[3]', {})
    assert.deepEqual(paths(diffs[2].removed), ['list.3.price'])
    assert.ok('value' in diffs[2].removed[0])
    assert.strictEqual(diffs[2].removed[0].value, undefined)

    // A never-existing key appears in no group of any round
    let allEntries = diffs.flatMap(diff => [
      ...diff.added,
      ...diff.changed,
      ...diff.removed
    ])
    check(
      allEntries.every(entry => entry.path !== 'list.2.price'),
      'a missing key must never appear in any diff group'
    )

    // Missing -> value is an addition, not a change
    $store.setKey('list[3]', { price: 9 })
    assert.deepEqual(paths(diffs[3].added), ['list.3.price'])
    assert.equal(diffs[3].changed.length, 0)
  }

  // --- Subtree replacement: shared branches produce no events ---
  {
    let shared = { price: 9 }
    let $store = deepMap({ root: { drop: { price: 1 }, keep: shared } })
    let diffs = []
    $store.listenPaths('root.*.price', diff => diffs.push(diff))
    assert.deepEqual(paths(diffs[0].added), ['root.drop.price', 'root.keep.price'])

    $store.setKey('root', { drop: { price: 2 }, extra: { price: 3 }, keep: shared })
    assert.deepEqual(paths(diffs[1].added), ['root.extra.price'])
    assert.deepEqual(changes(diffs[1].changed), [['root.drop.price', 1, 2]])
    assert.deepEqual(diffs[1].removed, [])

    $store.setKey('root', { keep: shared })
    assert.deepEqual(paths(diffs[2].removed), ['root.drop.price', 'root.extra.price'])
    assert.equal(diffs[2].added.length + diffs[2].changed.length, 0)

    let later = diffs.slice(1).flatMap(diff => [
      ...diff.added,
      ...diff.changed,
      ...diff.removed
    ])
    check(
      later.every(entry => entry.path !== 'root.keep.price'),
      'a structurally shared branch must not be re-reported'
    )
  }

  // --- Index moves: path identity wins over object identity ---
  {
    let a = { price: 1 }
    let $store = deepMap({ list: [a] })
    let diffs = []
    $store.listenPaths('list.*', diff => diffs.push(diff))
    assert.deepEqual(paths(diffs[0].added), ['list.0'])
    assert.strictEqual(diffs[0].added[0].value, a)

    // The same object moves from index 0 to index 1
    let x = { price: 100 }
    $store.setKey('list', [x, a])
    assert.deepEqual(paths(diffs[1].added), ['list.1'])
    assert.strictEqual(diffs[1].added[0].value, a)
    assert.deepEqual(paths(diffs[1].changed), ['list.0'])
    assert.strictEqual(diffs[1].changed[0].oldValue, a)
    assert.strictEqual(diffs[1].changed[0].value, x)
    assert.deepEqual(diffs[1].removed, [])

    // Array splice shifts every index after the removed one
    let b = { price: 2 }
    let c = { price: 3 }
    let $shift = deepMap({ list: [a, b, c] })
    let shiftDiffs = []
    $shift.listenPaths('list.*.price', diff => shiftDiffs.push(diff))
    $shift.setKey('list[0]', undefined)
    assert.deepEqual(changes(shiftDiffs[1].changed), [
      ['list.0.price', 1, 2],
      ['list.1.price', 2, 3]
    ])
    assert.deepEqual(
      shiftDiffs[1].removed.map(entry => [entry.path, entry.value]),
      [['list.2.price', 3]]
    )
  }

  // --- Re-entry: setKey inside the callback is the next independent round ---
  {
    let $store = deepMap({ n: { v: 1 } })
    let rounds = []
    let fired = false
    $store.listenPaths('n.v', diff => {
      rounds.push(diff)
      if (!fired) {
        fired = true
        $store.setKey('n.v', 2)
      }
    })
    assert.equal(rounds.length, 2)
    assert.deepEqual(
      rounds[0].added.map(entry => [entry.path, entry.value]),
      [['n.v', 1]]
    )
    assert.deepEqual(changes(rounds[1].changed), [['n.v', 1, 2]])
    // The first round's old/new sets were not mutated by the nested round
    assert.equal(rounds[0].added.length, 1)
    assert.equal(rounds[0].changed.length, 0)
    assert.equal(rounds[0].removed.length, 0)

    // Re-entry during a notification round works the same way
    let seen = []
    let firedAgain = false
    $store.listenPaths('n.v', diff => {
      if (diff.added.length) return
      seen.push(diff)
      if (!firedAgain) {
        firedAgain = true
        $store.setKey('n.v', 5)
      }
    })
    $store.setKey('n.v', 3)
    assert.deepEqual(seen.map(diff => changes(diff.changed)[0]), [
      ['n.v', 2, 3],
      ['n.v', 3, 5]
    ])
  }

  // --- Unbind: shared prefix index, independent lifecycles ---
  {
    let $store = deepMap({ a: { b: 1, c: 2 } })
    let bDiffs = []
    let allDiffs = []
    let unbindB = $store.listenPaths('a.b', diff => bDiffs.push(diff))
    let unbindAll = $store.listenPaths('a.*', diff => allDiffs.push(diff))
    assert.equal($store.lc, 1, 'subscriptions share one store listener')
    assert.deepEqual(paths(bDiffs[0].added), ['a.b'])
    assert.deepEqual(paths(allDiffs[0].added), ['a.b', 'a.c'])

    unbindB()
    unbindB()
    $store.setKey('a.b', 10)
    assert.equal(bDiffs.length, 1, 'unbound pattern must not fire again')
    assert.equal(allDiffs.length, 2, 'unbinding one pattern must not break another')
    assert.deepEqual(changes(allDiffs[1].changed), [['a.b', 1, 10]])

    unbindAll()
    assert.equal($store.lc, 0, 'last unbind detaches the shared listener')
    $store.setKey('a.b', 20)
    assert.equal(allDiffs.length, 2)
  }

  // --- Whole-value set() and stable path sorting ---
  {
    let $store = deepMap({})
    let diffs = []
    $store.listenPaths('items.*.price', diff => diffs.push(diff))
    assert.deepEqual(diffs[0].added, [])

    let items = []
    for (let i = 0; i < 11; i++) items.push({ price: i * 10 })
    $store.set({ items })
    assert.deepEqual(
      paths(diffs[1].added),
      Array.from({ length: 11 }, (_, i) => `items.${i}.price`),
      'paths are sorted segment-wise with numeric indices in order'
    )
  }

  // --- Access counter: a single leaf update must not rescan the tree ---
  {
    let accesses = []
    let sections = {}
    for (let i = 0; i < 1000; i++) {
      let branch = {}
      Object.defineProperty(branch, 'price', {
        enumerable: true,
        get() {
          accesses.push(i)
          return i
        }
      })
      sections[`s${i}`] = branch
    }
    let $store = deepMap({ sections })
    let diffs = []
    $store.listenPaths('sections.*.price', diff => diffs.push(diff))
    assert.equal(diffs[0].added.length, 1000)
    assert.equal(accesses.length, 1000, 'the initial scan visits every leaf once')

    accesses.length = 0
    $store.setKey('sections.s500.price', 42)
    check(
      accesses.length <= 5,
      `single leaf update must not scan 1000 branches, got ${accesses.length} leaf reads`
    )
    check(
      accesses.every(i => i === 500),
      'structurally shared branches must not be re-traversed'
    )
    assert.deepEqual(changes(diffs[1].changed), [['sections.s500.price', 500, 42]])
    assert.equal(diffs[1].added.length + diffs[1].removed.length, 0)
  }
}
