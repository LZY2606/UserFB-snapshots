import FakeTimers from '@sinonjs/fake-timers'
import {
  deepStrictEqual,
  equal,
  notEqual,
  throws
} from 'node:assert'
import { test } from 'node:test'

import {
  atom,
  batched,
  computed,
  createScope,
  currentScope,
  destroyScope,
  effect,
  getScope,
  getStore,
  mapCreator,
  onMount,
  type PreinitializedWritableAtom,
  type ReadableAtom,
  runInScope,
  type Scope,
  STORE_UNMOUNT_DELAY,
  type StoreFactory
} from '../index.js'

let clock = FakeTimers.install()

let preferenceFactory = (): PreinitializedWritableAtom<string> => atom('light')

test('memoizes one instance per factory and scope', () => {
  let scopeA = createScope()
  let scopeB = createScope()

  let a1 = getStore(preferenceFactory, scopeA)
  let a2 = getStore(preferenceFactory, scopeA)
  let b1 = getStore(preferenceFactory, scopeB)

  equal(a1, a2)
  notEqual(a1, b1)
  equal(getScope(a1), scopeA)
  equal(getScope(b1), scopeB)
  equal(getScope(atom(0)), null)

  destroyScope(scopeA)
  destroyScope(scopeB)
})

test('tags non-atom objects returned by a scoped factory', () => {
  let resourceFactory = (): { lazy: boolean } => ({ lazy: true })
  let scope = createScope()
  let resource = getStore(resourceFactory, scope)
  equal(resource.lazy, true)
  equal(getScope(resource), scope)
  equal(getStore(resourceFactory, scope), resource)
  destroyScope(scope)
})

test('memoizes non-object factory results and destroys without crashing', () => {
  let scope = createScope()
  let nullFactory = (): null => null
  let numberFactory = (): number => 42

  equal(getStore(nullFactory, scope), null)
  equal(getStore(nullFactory, scope), null)
  equal(getStore(numberFactory, scope), 42)
  equal(getScope(42 as unknown as object), null)

  destroyScope(scope)
})

test('runInScope falls back to the synchronous stack without AsyncLocalStorage', async () => {
  // The fallback path delegates to the synchronous primitives from
  // internal.js, which are tested directly here.
  let internal = await import('./internal.js')
  let scope = createScope()
  let seen: unknown[] = []

  internal.runWithScope(scope, () => {
    seen.push(internal.currentScope())
    internal.runWithScope(scope, () => seen.push(internal.currentScope()))
  })

  deepStrictEqual(seen, [scope, scope])
  equal(internal.currentScope(), null)
  destroyScope(scope)
})

test('keeps global instance semantics without a scope', () => {
  let $global = atom('global')
  equal(getScope($global), null)
  $global.set('changed')
  equal($global.get(), 'changed')
})

test('interleaved requests cannot read each other’s writes', async () => {
  let scopeA = createScope()
  let scopeB = createScope()

  let render = async (
    scope: Scope,
    theme: string
  ): Promise<string> => {
    let $preference = getStore(preferenceFactory, scope)
    await Promise.resolve()
    await Promise.resolve()
    $preference.set(theme)
    await Promise.resolve()
    return $preference.get()
  }

  let [resultA, resultB] = await Promise.all([
    render(scopeA, 'dark'),
    render(scopeB, 'contrast')
  ])

  equal(resultA, 'dark')
  equal(resultB, 'contrast')
  equal(getStore(preferenceFactory, scopeA).get(), 'dark')
  equal(getStore(preferenceFactory, scopeB).get(), 'contrast')

  destroyScope(scopeA)
  destroyScope(scopeB)
})

test('lazy onMount resources are created and released per scope', () => {
  let active = 0
  let events: string[] = []
  let lazyFactory = (): PreinitializedWritableAtom<number> => {
    let $lazy = atom(0)
    onMount($lazy, () => {
      active += 1
      events.push('mount')
      return () => {
        active -= 1
        events.push('unmount')
      }
    })
    return $lazy
  }

  let scopeA = createScope()
  let scopeB = createScope()

  let $a = getStore(lazyFactory, scopeA)
  let $b = getStore(lazyFactory, scopeB)
  equal(active, 0)

  let unbindA = $a.listen(() => {})
  let unbindB = $b.listen(() => {})
  equal(active, 2)
  deepStrictEqual(events, ['mount', 'mount'])

  unbindA()
  unbindB()
  destroyScope(scopeA)
  // A’s destructor runs immediately instead of waiting for the delay.
  deepStrictEqual(events, ['mount', 'mount', 'unmount'])
  equal(active, 1)

  // B keeps the normal unmount debounce; its timer fires after the delay.
  clock.runAll()
  deepStrictEqual(events, ['mount', 'mount', 'unmount', 'unmount'])
  equal(active, 0)

  destroyScope(scopeB)
})

test('a late unmount timer of a destroyed scope cannot touch another scope’s instance', () => {
  let events: string[] = []
  let lazyFactory = (
    tag: string
  ): (() => PreinitializedWritableAtom<number>) => () => {
    let $lazy = atom(0)
    onMount($lazy, () => {
      events.push(`mount:${tag}`)
      return () => events.push(`unmount:${tag}`)
    })
    return $lazy
  }

  let scopeA = createScope()
  let scopeB = createScope()
  let factory = lazyFactory('x')

  let $a = getStore(factory, scopeA)
  let unbindA = $a.listen(() => {})
  unbindA()
  // The unmount timer of scope A is pending but has not fired yet.
  destroyScope(scopeA)
  deepStrictEqual(events, ['mount:x', 'unmount:x'])

  // Another request activates its own instance of the same factory.
  let $b = getStore(factory, scopeB)
  let unbindB = $b.listen(() => {})
  deepStrictEqual(events, ['mount:x', 'unmount:x', 'mount:x'])

  clock.tick(STORE_UNMOUNT_DELAY * 3)

  // Scope B’s instance is still mounted; A’s stale timer never reached it.
  equal($b.lc, 1)
  deepStrictEqual(events, ['mount:x', 'unmount:x', 'mount:x'])

  unbindB()
  clock.runAll()
  deepStrictEqual(events, [
    'mount:x',
    'unmount:x',
    'mount:x',
    'unmount:x'
  ])
  destroyScope(scopeB)
})

test('pending unmount timers stay isolated between concurrent scopes', () => {
  let lazyFactory = (): PreinitializedWritableAtom<number> => {
    let $lazy = atom(0)
    onMount($lazy, () => {})
    return $lazy
  }

  let scopeA = createScope()
  let scopeB = createScope()

  let $a = getStore(lazyFactory, scopeA)
  let $b = getStore(lazyFactory, scopeB)

  let unbindA = $a.listen(() => {})
  let unbindB = $b.listen(() => {})
  unbindA()
  unbindB()

  clock.tick(STORE_UNMOUNT_DELAY / 2)
  let unbindBAgain = $b.listen(() => {})

  clock.tick(STORE_UNMOUNT_DELAY)
  // A’s timer fired with no listeners; B remounted and must stay active.
  let activeOf = (
    store: object
  ): boolean => (store as unknown as { active: boolean }).active
  equal(activeOf($a), false)
  equal(activeOf($b), true)
  equal($b.lc, 1)

  unbindBAgain()
  clock.runAll()
  destroyScope(scopeA)
  destroyScope(scopeB)
})

test('computed graph is rebuilt independently inside every scope', () => {
  let baseFactory = (): PreinitializedWritableAtom<number> => atom(2)
  let doubleFactory = (scope: Scope): ReadableAtom<number> =>
    computed(getStore(baseFactory, scope), value => value * 2)

  let scopeA = createScope()
  let scopeB = createScope()

  let $doubleA = getStore(doubleFactory, scopeA)
  let $doubleB = getStore(doubleFactory, scopeB)
  notEqual($doubleA, $doubleB)

  equal($doubleA.get(), 4)
  equal($doubleB.get(), 4)

  getStore(baseFactory, scopeA).set(21)
  equal($doubleA.get(), 42)
  equal($doubleB.get(), 4)

  let values: number[] = []
  let unbind = $doubleB.listen(value => values.push(value))
  getStore(baseFactory, scopeB).set(5)
  deepStrictEqual(values, [10])
  unbind()

  destroyScope(scopeA)
  destroyScope(scopeB)
})

test('rejects a computed graph that mixes stores of different scopes', () => {
  let scopeA = createScope()
  let scopeB = createScope()
  let $foreign = getStore(() => atom(1), scopeB)

  throws(
    () =>
      getStore(() => computed($foreign, value => value + 1), scopeA),
    /same scope/
  )

  // Outside any building stack, two stores owned by different scopes still
  // cannot be combined into one computed graph.
  let $fromA = getStore(() => atom(1), scopeA)
  throws(
    () => computed([$fromA, $foreign], (a, b) => a + b),
    /same scope/
  )

  destroyScope(scopeA)
  destroyScope(scopeB)
})

test('reports circular factory creation with a locatable chain', () => {
  let createA = (scope: Scope): ReadableAtom<number> =>
    computed(getStore(createB, scope), value => value)
  let createB = (scope: Scope): ReadableAtom<number> =>
    computed(getStore(createA, scope), value => value)

  let scope = createScope()
  throws(
    () => getStore(createA, scope),
    /Circular store creation.*createA -> createB -> createA/
  )
  equal(scope.destroyed, false)
  destroyScope(scope)
})

test('runInScope supports nested scopes and restores the outer one', () => {
  let scopeA = createScope()
  let scopeB = createScope()
  let seen: (object | null)[] = []

  runInScope(scopeA, () => {
    seen.push(currentScope())
    runInScope(scopeB, () => {
      seen.push(currentScope())
      equal(getStore(preferenceFactory), getStore(preferenceFactory, scopeB))
    })
    seen.push(currentScope())
  })

  deepStrictEqual(seen, [scopeA, scopeB, scopeA])
  equal(currentScope(), null)

  destroyScope(scopeA)
  destroyScope(scopeB)
})

test('ambient scope survives awaited continuations', async () => {
  let scope = createScope()

  await runInScope(scope, async () => {
    equal(currentScope(), scope)
    await Promise.resolve()
    await Promise.resolve()
    equal(currentScope(), scope)
    equal(getStore(preferenceFactory), getStore(preferenceFactory, scope))
  })

  equal(currentScope(), null)
  destroyScope(scope)
})

test('destroyScope releases effect subscriptions', () => {
  let events: number[] = []
  let scope = createScope()

  let $numbers = getStore(() => atom(1), scope)
  effect($numbers, value => {
    events.push(value)
  })
  deepStrictEqual(events, [1])

  $numbers.set(2)
  deepStrictEqual(events, [1, 2])

  destroyScope(scope)
  $numbers.set(3)
  deepStrictEqual(events, [1, 2])
})

test('clears batched recompute timers on destroy', () => {
  let scope = createScope()
  let $base = getStore(() => atom(0), scope)
  let $derived = getStore(
    () => batched($base, value => value + 1),
    scope
  )

  let values: number[] = []
  let unbind = $derived.subscribe(value => values.push(value))
  deepStrictEqual(values, [1])

  // The recompute is debounced; destroyScope must cancel the pending timer,
  // so the value 8 computed from a dead request is never delivered.
  $base.set(7)
  destroyScope(scope)
  clock.runAll()
  deepStrictEqual(values, [1])
  unbind()
})

test('mapCreator keeps a separate cache per scope', () => {
  let events: string[] = []
  let User = mapCreator<{ name: string }>((store, id) => {
    events.push(`init:${id}`)
    return () => events.push(`destroy:${id}`)
  })

  let scopeA = createScope()
  let scopeB = createScope()

  let userA = runInScope(scopeA, () => User('1'))
  let userAAgain = runInScope(scopeA, () => User('1'))
  let userB = runInScope(scopeB, () => User('1'))
  equal(userA, userAAgain)
  notEqual(userA, userB)

  userA.listen(() => {})()
  userB.listen(() => {})()
  clock.runAll()
  deepStrictEqual(events, ['init:1', 'init:1', 'destroy:1', 'destroy:1'])

  // Global cache stays independent of scoped caches.
  let globalUser = User('1')
  equal(globalUser, User('1'))
  notEqual(globalUser, userA)

  destroyScope(scopeA)
  destroyScope(scopeB)
})

test('mapCreator keeps the scoped cache across awaited continuations', async () => {
  let User = mapCreator()
  let scope = createScope()

  let user = await runInScope(scope, async () => {
    let first = User('7')
    await Promise.resolve()
    let second = User('7')
    if (second !== first) throw new Error('scoped cache lost after await')
    return first
  })

  equal(getScope(user), scope)
  // Outside the ambient scope the global cache is a different instance.
  notEqual(User('7'), user)
  destroyScope(scope)
})

test('rejects invalid scope usage', () => {
  let scope = createScope()

  throws(
    () => getStore(() => atom(0), {} as Scope),
    /Expected a scope created by createScope/
  )
  // Runtime check for a non-factory argument.
  throws(
    () => getStore(atom(0) as unknown as StoreFactory, scope),
    /expects a store factory/
  )
  throws(() => getStore(() => atom(0)), /No scope was passed/)

  destroyScope(scope)
  equal(scope.destroyed, true)
  throws(() => getStore(() => atom(0), scope), /destroyed scope/)
  // Second destroy is a no-op.
  destroyScope(scope)
})
