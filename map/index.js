import { noteStoreChange } from '../action/index.js'
import { atom } from '../atom/index.js'

/* @__NO_SIDE_EFFECTS__ */
export const map = (initial = {}) => {
  let $map = atom(initial)
  $map.eqKey = Object.is

  $map.setKey = function (key, value) {
    let oldMap = $map.value
    if (typeof value === 'undefined' && key in $map.value) {
      $map.value = { ...$map.value }
      delete $map.value[key]
      noteStoreChange($map, oldMap)
      $map.notify(oldMap, key)
    } else if (!$map.eqKey($map.value[key], value, key)) {
      $map.value = {
        ...$map.value,
        [key]: value
      }
      noteStoreChange($map, oldMap)
      $map.notify(oldMap, key)
    }
  }

  return $map
}
