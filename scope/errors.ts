import {
  atom,
  computed,
  createScope,
  currentScope,
  destroyScope,
  getScope,
  getStore,
  type PreinitializedWritableAtom,
  runInScope,
  type Scope,
  type StoreFactory
} from '../index.js'

let scope: Scope = createScope()

let numberFactory: StoreFactory<PreinitializedWritableAtom<number>> = () =>
  atom(0)
let $count = getStore(numberFactory, scope)
let count: number = $count.get()

// The scope argument is optional inside a runInScope callback.
let doubled: number = runInScope(scope, () => {
  let active: Scope | null = currentScope()
  let $inner = getStore(numberFactory)
  return $inner.get() * 2
})

let owner: Scope | null = getScope($count)

let stringFactory = (): PreinitializedWritableAtom<string> => atom('')
let $text = getStore(stringFactory, scope)
let text: string = $text.get()

// A computed store built from a scoped dependency keeps its value type.
let $derived = getStore(
  () => computed($count, value => value + 1),
  scope
)
let derived: number = $derived.get()

// THROWS Argument of type 'number' is not assignable to parameter of type 'StoreFactory<unknown>'
getStore(4, scope)

// THROWS Argument of type 'string' is not assignable to parameter of type 'Scope'
getStore(numberFactory, 'not-a-scope')

// THROWS Argument of type 'number' is not assignable to parameter of type 'Scope'
destroyScope(4)

destroyScope(scope)
console.log(count, doubled, owner, text, derived)
