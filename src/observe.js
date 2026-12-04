import {
  isObj,
  defineBubblingProperties,
  getInstanceMethodKeys,
  setHiddenKey
} from './tools.js'
import {
  createNode,
  unitFor,
  trackRead,
  recordMutation,
  isInternalKey
} from './reactive.js'

const observedSymbol = Symbol('__observed')
const HANDLER_KEY = '__handler'

/**
 * @typedef {Object} Options - Observe options.
 * @property {string[]} [props] - Observe only the properties listed.
 * @property {string[]} [ignore] - Ignore the properties listed.
 * @property {boolean | number} [batch] -
 *  Batch computed properties calls, wrapping them in a queueMicrotask and
 *  executing them in a new context and preventing excessive calls.
 *  If batch is an integer, the calls will be debounced by the value in milliseconds using setTimemout.
 * @prop {boolean} [deep] - Recursively observe nested objects and when setting new properties.
 * @prop {boolean} [bind] - Automatically bind methods to the observed object.
 */

function isArrayIndexKey(key) {
  if (typeof key !== 'string') return false
  if (key === '-0') return false
  const n = Number(key)
  return Number.isInteger(n) && n >= 0 && String(n) === key
}

function descriptorSig(desc) {
  if (!desc) return null
  return [desc.enumerable, desc.configurable, desc.writable, desc.value]
}

function sameDescriptorSig(a, b) {
  if (a === null || b === null) return a === b
  return a[0] === b[0] && a[1] === b[1] && a[2] === b[2] && Object.is(a[3], b[3])
}

/**
 * Observes an object or an array and returns a proxified version which reacts on mutations.
 *
 * @template O
 * @param {O} obj - The object to observe.
 * @param {Options} options - Options
 * @returns {O} - A proxy wrapping the object.
 */
export function observe(obj, options = {}) {
  // 'deep' is slower but reasonable; 'shallow' a performance enhancement but with side-effects
  const {
    props,
    ignore,
    batch,
    deep = true,
    bubble,
    bind
  } = options

  // Ignore if the object is already observed (access through the proxy so the
  // observedSymbol trap answers for proxies created by a previous call).
  if (obj && obj[observedSymbol]) {
    return obj
  }

  // If the prop is explicitely not excluded
  const isWatched = (prop, value) =>
    prop !== observedSymbol &&
    (
      !props ||
            props instanceof Array && props.includes(prop) ||
            typeof props === 'function' && props(prop, value)
    ) && (
      !ignore ||
            !(ignore instanceof Array && ignore.includes(prop)) &&
            !(typeof ignore === 'function' && ignore(prop, value))
    )

  // Read tracking / structural projection only covers watched, non-internal keys.
  const isTracked = (prop, value) => !isInternalKey(prop) && isWatched(prop, value)

  // If the deep flag is set, observe nested objects/arrays
  if (deep && obj && typeof obj === 'object') {
    Object.entries(obj).forEach(function([key, val]) {
      if (isObj(val) && isWatched(key, val)) {
        obj[key] = observe(val, options)
        // If bubble is set, we add keys to the object used to bubble up the mutation
        if (bubble) {
          defineBubblingProperties(obj[key], key, obj)
        }
      }
    })
  }

  // One reactive node per proxy/target pair. Read units (value/has/keys/
  // descriptor) hold the computed subscribers.
  const node = createNode(obj, { batch, isTracked })

  // Proxify the object in order to intercept get/has/ownKeys/descriptor and
  // every mutation path (set/delete/defineProperty).
  const proxy = new Proxy(obj, {
    get(target, prop) {
      if (prop === observedSymbol)
        return true

      // Track the actual value read (Object.is comparison on the core side).
      if (isTracked(prop, target[prop])) {
        trackRead(node, 'get', prop)
      }

      return target[prop]
    },

    has(target, prop) {
      if (isTracked(prop, target[prop])) {
        trackRead(node, 'has', prop)
      }
      return Reflect.has(target, prop)
    },

    ownKeys(target) {
      // The ordered key array unit. Symbol keys stay as-is.
      trackRead(node, 'keys', null)
      return Reflect.ownKeys(target)
    },

    getOwnPropertyDescriptor(target, prop) {
      if (isTracked(prop, target[prop])) {
        trackRead(node, 'desc', prop)
      }
      return Reflect.getOwnPropertyDescriptor(target, prop)
    },

    set(target, prop, value) {
      if (prop === HANDLER_KEY) {
        // Don't track bubble handlers as data.
        setHiddenKey(target, HANDLER_KEY, value)
        return true
      }

      if (!isWatched(prop, value)) {
        // If the prop is ignored / not selected, write through without reacting.
        target[prop] = value
        return true
      }

      const isLength = Array.isArray(target) && prop === 'length'
      const oldValue = target[prop]

      // Plain assignment to an identical value is a no-op (length writes are
      // always inspected because truncation deletes indexed properties).
      if (!isLength && Object.is(oldValue, value)) {
        return true
      }

      const preDesc = Reflect.getOwnPropertyDescriptor(target, prop)
      const preKeys = isLength ? Reflect.ownKeys(target) : null
      // Snapshot the indexed elements before a length truncation removes them.
      const preIndexInfo = new Map()
      if (isLength && Array.isArray(target)) {
        for (const key of preKeys) {
          if (isArrayIndexKey(key)) {
            preIndexInfo.set(key, {
              value: target[key],
              desc: Reflect.getOwnPropertyDescriptor(target, key)
            })
          }
        }
      }
      const deletedIndexKeys = []

      const deeper = deep && isObj(value)
      const storedValue = deeper ? observe(value, options) : value

      if (isLength) {
        // Assigning length applies the truncation/growth and the engine removes
        // the surplus indexed own properties.
        target.length = value
        const postKeys = Reflect.ownKeys(target)
        const postSet = new Set(postKeys)
        for (const key of preKeys) {
          if (isArrayIndexKey(key) && !postSet.has(key)) {
            deletedIndexKeys.push(key)
          }
        }
      } else {
        target[prop] = storedValue
      }

      // Co-opt assigned object into bubbling if appropriate.
      if (deeper && bubble) {
        defineBubblingProperties(storedValue, prop, target)
      }

      const units = []
      const seeds = []

      if (isLength) {
        const lengthChanged = !Object.is(oldValue, target.length)
        if (lengthChanged) {
          units.push(unitFor(node, 'get', 'length'))
        }
        if (deletedIndexKeys.length > 0 || !sameKeyOrder(preKeys, Reflect.ownKeys(target))) {
          units.push(node.keysUnit)
        }
        if (lengthChanged) {
          seeds.push({ key: 'length', entryValue: oldValue, entryDesc: preDesc })
        }
        // Truncation deletes indices: each deleted index is its own change for
        // get/has/descriptor readers and for handler coalescing.
        for (const key of deletedIndexKeys) {
          units.push(
            unitFor(node, 'get', key),
            unitFor(node, 'has', key),
            unitFor(node, 'desc', key)
          )
          const info = preIndexInfo.get(key)
          seeds.push({
            key,
            entryValue: info ? info.value : undefined,
            entryDesc: info ? info.desc : undefined
          })
        }
      } else {
        const postDesc = Reflect.getOwnPropertyDescriptor(target, prop)
        if (!Object.is(oldValue, target[prop])) {
          units.push(unitFor(node, 'get', prop))
        }
        units.push(unitFor(node, 'desc', prop))
        if (!preDesc || !postDesc) {
          units.push(unitFor(node, 'has', prop))
          units.push(node.keysUnit)
        }
        seeds.push({ key: prop, entryValue: oldValue, entryDesc: preDesc })
      }

      recordMutation(node, units, seeds)
      return true
    },

    deleteProperty(target, prop) {
      if (isInternalKey(prop)) {
        return Reflect.deleteProperty(target, prop)
      }
      if (!isWatched(prop, target[prop])) {
        return Reflect.deleteProperty(target, prop)
      }

      const preDesc = Reflect.getOwnPropertyDescriptor(target, prop)
      if (!preDesc) {
        return true
      }
      const oldValue = target[prop]
      const ok = Reflect.deleteProperty(target, prop)
      if (!ok) return false

      recordMutation(node, [
        unitFor(node, 'get', prop),
        unitFor(node, 'has', prop),
        unitFor(node, 'desc', prop),
        node.keysUnit
      ], [{ key: prop, entryValue: oldValue, entryDesc: preDesc }])
      return true
    },

    defineProperty(target, prop, descriptor) {
      if (isInternalKey(prop)) {
        return Reflect.defineProperty(target, prop, descriptor)
      }
      if (!isWatched(prop, target[prop])) {
        return Reflect.defineProperty(target, prop, descriptor)
      }

      const preDesc = Reflect.getOwnPropertyDescriptor(target, prop)
      const oldValue = target[prop]
      const ok = Reflect.defineProperty(target, prop, descriptor)
      if (!ok) return false
      const postDesc = Reflect.getOwnPropertyDescriptor(target, prop)

      if (sameDescriptorSig(descriptorSig(preDesc), descriptorSig(postDesc))) {
        return true
      }

      const units = [unitFor(node, 'desc', prop)]
      if (!preDesc || !postDesc) {
        units.push(unitFor(node, 'has', prop))
        units.push(node.keysUnit)
      }
      if (!Object.is(oldValue, target[prop])) {
        units.push(unitFor(node, 'get', prop))
      }

      recordMutation(node, units, [{ key: prop, entryValue: oldValue, entryDesc: preDesc }])
      return true
    }
  })

  node.proxy = proxy

  if (bind) {
    // Need this for binding es6 classes methods which are stored in the object prototype
    getInstanceMethodKeys(obj).forEach(key => obj[key] = obj[key].bind(proxy))
  }

  return proxy
}

function sameKeyOrder(a, b) {
  if (a.length !== b.length) return false
  for (let i = 0; i < a.length; i++) {
    if (!Object.is(a[i], b[i])) return false
  }
  return true
}
