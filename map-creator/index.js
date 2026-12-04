import { clean } from '../clean-stores/index.js'
import { onMount } from '../lifecycle/index.js'
import { map } from '../map/index.js'
import { currentScope } from '../scope/index.js'

export function mapCreator(init) {
  // Per-scope caches die together with their scope; Creator.cache keeps the
  // historical global cache for stores created outside of any scope.
  let scopedCaches = new WeakMap()

  let cacheFor = scope => {
    if (!scope) return Creator.cache
    let cache = scopedCaches.get(scope)
    if (!cache) {
      cache = {}
      scopedCaches.set(scope, cache)
    }
    return cache
  }

  Creator.build = (id, ...args) => {
    let cache = cacheFor(currentScope())
    let store = map({ id })
    onMount(store, () => {
      let destroy
      if (init) destroy = init(store, id, ...args)
      return () => {
        delete cache[id]
        if (destroy) destroy()
      }
    })
    return store
  }

  function Creator(id, ...args) {
    if (id in Object.prototype) throw Error(id)
    let cache = cacheFor(currentScope())
    if (!cache[id]) {
      cache[id] = Creator.build(id, ...args)
    }
    return cache[id]
  }

  Creator.cache = {}

  if (process.env.NODE_ENV !== 'production') {
    Creator[clean] = () => {
      for (let id in Creator.cache) {
        Creator.cache[id][clean]()
      }
      Creator.cache = {}
    }
  }

  return Creator
}
