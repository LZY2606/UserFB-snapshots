import { atom } from '../atom/index.js'
import { warn } from '../warn/index.js'
import { listenPaths } from './listen-paths.js'
import { getPath, setPath } from './path.js'

export { getPath, setByKey, setPath } from './path.js'
export { listenPaths, parsePathPattern } from './listen-paths.js'

/* @__NO_SIDE_EFFECTS__ */
export const deepMap = (initial = {}) => {
  if (process.env.NODE_ENV !== 'production') {
    warn(
      'Move to deepmap() from @nanostores/deepmap. ' +
        'deepmap() will be removed in 2.0.'
    )
  }

  let $deepMap = atom(initial)
  $deepMap.setKey = (key, value) => {
    if (getPath($deepMap.value, key) !== value) {
      let oldValue = $deepMap.value
      $deepMap.value = setPath($deepMap.value, key, value)
      $deepMap.notify(oldValue, key)
    }
  }
  $deepMap.listenPaths = (pattern, callback) =>
    listenPaths($deepMap, pattern, callback)
  return $deepMap
}

export function getKey(store, key) {
  let value = store.get()
  return getPath(value, key)
}
