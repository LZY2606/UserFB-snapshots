import { deepMap } from '../deep-map/index.js'

function paths(round, kind) {
  return round[kind].map(entry => entry.path)
}

export default async ({ assert, check }) => {
  // --- Escaped keys: `.`, `*` and `\` inside object keys -------------------
  {
    let $esc = deepMap({ 'a.b': { c: 1 }, 'k*': { d: 2 }, 'b\\c': { e: 3 } })
    let rounds = []
    let unbind = $esc.listenPaths('a\\.b.c', diff => rounds.push(diff))
    assert.equal(rounds.length, 1, 'initial match set emitted on subscribe')
    assert.deepEqual(paths(rounds[0], 'added'), ['a\\.b.c'])
    assert.equal(rounds[0].added[0].value, 1)
    assert.equal(rounds[0].removed.length + rounds[0].changed.length, 0)

    $esc.set({ 'a.b': { c: 2 }, 'k*': { d: 2 }, 'b\\c': { e: 3 } })
    assert.equal(rounds.length, 2, 'whole-value set() produces a round')
    assert.deepEqual(
      rounds[1].changed.map(e => [e.path, e.oldValue, e.value]),
      [['a\\.b.c', 1, 2]]
    )
    unbind()

    let starRounds = []
    $esc.listenPaths('k\\*.d', diff => starRounds.push(diff))
    assert.deepEqual(paths(starRounds[0], 'added'), ['k\\*.d'])
    assert.equal(starRounds[0].added[0].value, 2)

    let backslashRounds = []
    $esc.listenPaths('b\\\\c.e', diff => backslashRounds.push(diff))
    assert.deepEqual(paths(backslashRounds[0], 'added'), ['b\\\\c.e'])
    assert.equal(backslashRounds[0].added[0].value, 3)
  }

  // --- Invalid patterns are rejected before mounting a listener ------------
  {
    let $inv = deepMap({ a: { b: 1 } })
    let before = $inv.lc
    let invalid = [
      '',
      '.',
      'a..b',
      '.a',
      'a.',
      '**',
      'a.**',
      '*.**.*',
      'a*',
      '*a',
      'a*b',
      'a\\',
      '\\q',
      'a.\\x.b'
    ]
    for (let bad of invalid) {
      assert.throws(
        () => $inv.listenPaths(bad, () => {}),
        /listenPaths/,
        `pattern ${JSON.stringify(bad)} must be rejected`
      )
    }
    assert.throws(() => $inv.listenPaths(42, () => {}), /listenPaths/)
    assert.equal($inv.lc, before, 'rejected patterns must not mount listeners')
  }

  // --- Explicit undefined vs missing field ---------------------------------
  {
    let $u = deepMap({ a: { b: undefined, c: 1 } })
    let rounds = []
    $u.listenPaths('a.*', diff => rounds.push(diff))
    assert.equal(rounds.length, 1)
    assert.deepEqual(paths(rounds[0], 'added'), ['a.b', 'a.c'])
    check(
      rounds[0].added[0].value === undefined,
      'a.b exists with an explicit undefined value'
    )

    $u.set({ a: { c: 1 } })
    assert.equal(rounds.length, 2)
    assert.deepEqual(paths(rounds[1], 'removed'), ['a.b'])
    check(
      rounds[1].removed[0].value === undefined,
      'removed entry keeps the explicit undefined old value'
    )
    assert.equal(rounds[1].added.length, 0)
    assert.equal(rounds[1].changed.length, 0)

    $u.set({ a: { c: 1 } })
    assert.equal(rounds.length, 2, 'no matching change means no callback')

    $u.set({ a: { b: undefined, c: 1 } })
    assert.equal(rounds.length, 3)
    assert.deepEqual(paths(rounds[2], 'added'), ['a.b'])
    check(rounds[2].added[0].value === undefined)

    $u.set({ a: { b: 7, c: 1 } })
    assert.equal(rounds.length, 4)
    assert.deepEqual(
      rounds[3].changed.map(e => [e.path, e.oldValue, e.value]),
      [['a.b', undefined, 7]],
      'undefined -> 7 is a change, not an add'
    )
  }

  // --- Sparse arrays and splice index shifts --------------------------------
  {
    // eslint-disable-next-line no-sparse-arrays
    let $sp = deepMap({ list: [1, , 3] })
    let rounds = []
    $sp.listenPaths('list.*', diff => rounds.push(diff))
    assert.deepEqual(
      paths(rounds[0], 'added'),
      ['list.0', 'list.2'],
      'array holes are missing, not undefined'
    )

    $sp.set({ list: [1, 2, 3] })
    assert.deepEqual(
      rounds[1].added.map(e => [e.path, e.value]),
      [['list.1', 2]]
    )
    assert.equal(rounds[1].changed.length, 0)

    $sp.setKey('list[0]', undefined) // splice removes index 0
    assert.deepEqual(
      rounds[2].changed.map(e => [e.path, e.oldValue, e.value]),
      [
        ['list.0', 1, 2],
        ['list.1', 2, 3]
      ],
      'splice shifts are reported per path'
    )
    assert.deepEqual(
      rounds[2].removed.map(e => [e.path, e.value]),
      [['list.2', 3]]
    )
  }

  // --- Deep pattern: subtree replacement, new parents, leaf deletion --------
  {
    let $tree = deepMap({
      sections: { s1: { items: [{ price: 1 }, { price: 2 }] } }
    })
    let rounds = []
    $tree.listenPaths('sections.*.items.*.price', diff => rounds.push(diff))
    assert.deepEqual(paths(rounds[0], 'added'), [
      'sections.s1.items.0.price',
      'sections.s1.items.1.price'
    ])

    $tree.setKey('sections.s1.items', [{ price: 9 }])
    assert.deepEqual(
      rounds[1].changed.map(e => [e.path, e.oldValue, e.value]),
      [['sections.s1.items.0.price', 1, 9]]
    )
    assert.deepEqual(
      rounds[1].removed.map(e => [e.path, e.value]),
      [['sections.s1.items.1.price', 2]],
      'replacing a subtree removes leaves that disappeared'
    )

    $tree.setKey('sections.s2', { items: [{ price: 5 }] })
    assert.deepEqual(
      rounds[2].added.map(e => [e.path, e.value]),
      [['sections.s2.items.0.price', 5]],
      'a new parent object surfaces its matching leaves'
    )

    $tree.setKey('sections.s2.items[0].price', undefined)
    assert.deepEqual(
      rounds[3].removed.map(e => [e.path, e.value]),
      [['sections.s2.items.0.price', 5]],
      'deleting a leaf removes it from the match set'
    )

    $tree.setKey('sections.s1', undefined)
    assert.deepEqual(paths(rounds[4], 'removed'), [
      'sections.s1.items.0.price'
    ])
  }

  // --- Object identity must not swallow path moves --------------------------
  {
    let x = { id: 'x' }
    let y = { id: 'y' }
    let $mv = deepMap({ items: [x] })
    let rounds = []
    $mv.listenPaths('items.*', diff => rounds.push(diff))
    assert.equal(rounds[0].added.length, 1)
    check(rounds[0].added[0].value === x)

    $mv.set({ items: [y, x] }) // x moves from items.0 to items.1
    assert.deepEqual(paths(rounds[1], 'changed'), ['items.0'])
    assert.deepEqual(paths(rounds[1], 'added'), ['items.1'])
    check(
      rounds[1].added[0].value === x,
      'the same object at a new path is an add, not a silent move'
    )
    check(rounds[1].changed[0].oldValue === x)
    check(rounds[1].changed[0].value === y)

    $mv.set({ items: [y] })
    assert.deepEqual(paths(rounds[2], 'removed'), ['items.1'])
    check(rounds[2].removed[0].value === x)
    assert.equal(rounds[2].changed.length, 0, 'untouched path 0 stays quiet')
  }

  // --- Re-entrant setKey: independent rounds, frozen current round ----------
  {
    let $re = deepMap({ box: { v: 'a' } })
    let rounds = []
    let firstDiff
    $re.listenPaths('box.v', diff => {
      rounds.push(diff)
      if (rounds.length === 1) {
        firstDiff = diff
        check(
          Object.isFrozen(diff) &&
            Object.isFrozen(diff.added) &&
            Object.isFrozen(diff.removed) &&
            Object.isFrozen(diff.changed) &&
            Object.isFrozen(diff.added[0]),
          'the current round diff is frozen'
        )
        assert.throws(() => {
          diff.added.push({})
        }, TypeError)
        assert.throws(() => {
          diff.changed = []
        }, TypeError)
        // Re-entrant write: must form the next independent diff round
        $re.setKey('box.v', 'b')
      }
    })
    assert.equal(rounds.length, 2, 're-entrant setKey produced a second round')
    assert.deepEqual(
      rounds[1].changed.map(e => [e.path, e.oldValue, e.value]),
      [['box.v', 'a', 'b']]
    )
    check(rounds[0] === firstDiff, 'first round object was not replaced')
    assert.equal(firstDiff.added.length, 1)
    assert.equal(firstDiff.added[0].value, 'a', 'first round data is intact')
    check(firstDiff !== rounds[1], 'rounds are independent objects')
  }

  // --- Shared prefix index and unbind isolation -----------------------------
  {
    let $sh = deepMap({ a: { b: { c: 1, d: 2 } } })
    let r1 = []
    let r2 = []
    let before = $sh.lc
    let un1 = $sh.listenPaths('a.b.c', diff => r1.push(diff))
    let un2 = $sh.listenPaths('a.b.d', diff => r2.push(diff))
    assert.equal(r1.length, 1)
    assert.equal(r2.length, 1)
    check(
      $sh.lc === before + 1,
      'multiple patterns share a single store listener'
    )

    un1()
    un1() // second unbind is a no-op
    $sh.setKey('a.b.c', 10)
    $sh.setKey('a.b.d', 20)
    assert.equal(r1.length, 1, 'unbound pattern stays silent')
    assert.equal(r2.length, 2, 'sibling pattern is not broken by unbind')
    assert.deepEqual(
      r2[1].changed.map(e => [e.path, e.oldValue, e.value]),
      [['a.b.d', 2, 20]]
    )
    check($sh.lc === before + 1, 'shared listener survives partial unbind')

    un2()
    check($sh.lc === before, 'last unbind detaches the shared listener')
    $sh.setKey('a.b.d', 30)
    assert.equal(r2.length, 2)

    // Wildcard and literal patterns sharing a prefix
    let $mix = deepMap({ a: { b: 1, c: 2 } })
    let rA = []
    let rB = []
    let unA = $mix.listenPaths('a.*', diff => rA.push(diff))
    let unB = $mix.listenPaths('a.b', diff => rB.push(diff))
    assert.equal(rA[0].added.length, 2)
    assert.equal(rB[0].added.length, 1)
    unA()
    $mix.setKey('a.b', 5)
    assert.equal(rA.length, 1)
    assert.equal(rB.length, 2)
    assert.deepEqual(
      rB[1].changed.map(e => [e.path, e.oldValue, e.value]),
      [['a.b', 1, 5]]
    )
    unB()
  }

  // --- Access counter: a single leaf update must not scan other branches ----
  {
    let touched = new Set()
    let traps = 0
    let branches = {}
    for (let i = 0; i < 1000; i++) {
      let id = `k${i}`
      branches[id] = new Proxy(
        { leaf: i },
        {
          get(target, prop, receiver) {
            traps++
            touched.add(id)
            return Reflect.get(target, prop, receiver)
          },
          ownKeys(target) {
            traps++
            touched.add(id)
            return Reflect.ownKeys(target)
          }
        }
      )
    }
    let $big = deepMap({ br: branches })
    let rounds = []
    $big.listenPaths('br.*.leaf', diff => rounds.push(diff))
    assert.equal(rounds[0].added.length, 1000, 'initial full match set')

    touched.clear()
    traps = 0
    $big.setKey('br.k500.leaf', 42)
    assert.equal(rounds.length, 2)
    assert.deepEqual(
      rounds[1].changed.map(e => [e.path, e.oldValue, e.value]),
      [['br.k500.leaf', 500, 42]]
    )
    assert.equal(rounds[1].added.length + rounds[1].removed.length, 0)
    check(
      touched.size <= 1,
      `single leaf update touched ${touched.size} branches, expected at most 1`
    )
    check(
      traps < 20,
      `single leaf update caused ${traps} branch proxy traps, no 1000-branch scan`
    )
  }

  // --- Stable path sorting: numeric segments order numerically --------------
  {
    let items = []
    for (let i = 0; i < 12; i++) items.push({ v: i })
    let $sort = deepMap({ items })
    let rounds = []
    $sort.listenPaths('items.*.v', diff => rounds.push(diff))
    assert.deepEqual(
      paths(rounds[0], 'added'),
      items.map((_, i) => `items.${i}.v`),
      'initial set is sorted by numeric index, not lexicographically'
    )

    let next = items.map((item, i) =>
      [2, 5, 10].includes(i) ? { v: i * 100 } : item
    )
    $sort.set({ items: next })
    assert.deepEqual(paths(rounds[1], 'changed'), [
      'items.2.v',
      'items.5.v',
      'items.10.v'
    ])
  }

  // --- Single-level wildcard only -------------------------------------------
  {
    let $star = deepMap({ a: { b: 1 }, c: 2 })
    let rounds = []
    $star.listenPaths('*', diff => rounds.push(diff))
    assert.deepEqual(
      paths(rounds[0], 'added'),
      ['a', 'c'],
      '* matches exactly one level'
    )
    assert.deepEqual(rounds[0].added[0].value, { b: 1 })

    $star.setKey('a.b', 2)
    assert.equal(rounds.length, 2)
    assert.deepEqual(paths(rounds[1], 'changed'), ['a'])
    assert.equal(rounds[1].changed[0].oldValue.b, 1)
    assert.equal(rounds[1].changed[0].value.b, 2)
  }
}
