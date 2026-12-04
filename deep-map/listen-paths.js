// Pattern-based deep listeners for deepMap stores.
//
// A pattern is a dot-separated list of segments. A plain segment matches an
// object key or an array index, `*` matches exactly one level of any key.
// Inside a segment `\.`, `\*` and `\\` escape the special characters, so
// `a\.b.\*.price` watches the key "price" below the literal keys "a.b" and
// "*". Recursive wildcards are not supported: `*` must fill the whole
// segment. Invalid patterns are rejected before any listener is mounted.

const STAR = Symbol('listenPaths.*')
const NO_HITS = []
const NUMERIC = /^\d+$/
const SPECIAL = /[\\.*]/g
const NONE = {}

function fail(message) {
  throw new Error(`nanostores: listenPaths: ${message}`)
}

export function parsePathPattern(pattern) {
  if (typeof pattern !== 'string' || pattern === '') {
    fail('pattern must be a non-empty string')
  }
  let segments = []
  let raw = ''
  let key = ''
  let escaping = false
  let hadEscape = false
  let endSegment = () => {
    if (raw === '') fail(`empty segment in pattern "${pattern}"`)
    if (!hadEscape && raw === '*') {
      segments.push(STAR)
    } else {
      if (!hadEscape && raw.includes('*')) {
        fail(`wildcard "*" must fill the whole segment in pattern "${pattern}"`)
      }
      segments.push(key)
    }
    raw = key = ''
    hadEscape = false
  }
  for (let char of pattern) {
    if (escaping) {
      if (char !== '.' && char !== '*' && char !== '\\') {
        fail(`unsupported escape "\\${char}" in pattern "${pattern}"`)
      }
      key += char
      raw += char
      hadEscape = true
      escaping = false
    } else if (char === '\\') {
      escaping = true
    } else if (char === '.') {
      endSegment()
    } else {
      key += char
      raw += char
    }
  }
  if (escaping) fail(`dangling "\\" at the end of pattern "${pattern}"`)
  endSegment()
  return segments
}

// Compiled patterns of all subscriptions of one store form a shared trie:
// patterns with a common prefix share the same nodes. `version` is bumped
// on every structural change so cached walk frames along the changed path
// are rebuilt while untouched branches keep their frames.
function trieNode() {
  return { any: null, keys: null, subs: null, version: 0 }
}

function insertPattern(state, segments) {
  let node = state.root
  node.version++
  for (let segment of segments) {
    let child
    if (segment === STAR) {
      child = node.any ||= trieNode()
    } else {
      if (!node.keys) node.keys = new Map()
      child = node.keys.get(segment)
      if (!child) {
        child = trieNode()
        node.keys.set(segment, child)
      }
    }
    child.version++
    node = child
  }
  return node
}

// Removing one subscription only prunes trie branches that no other
// pattern uses, so unbinding can never break a different pattern.
function removePattern(state, segments, sub) {
  let stack = [state.root]
  let node = state.root
  for (let segment of segments) {
    node = segment === STAR ? node.any : node.keys && node.keys.get(segment)
    if (!node) return
    stack.push(node)
  }
  if (node.subs) {
    node.subs.delete(sub)
    if (!node.subs.size) node.subs = null
  }
  for (let i = stack.length - 1; i > 0; i--) {
    let child = stack[i]
    if (child.subs || child.any || (child.keys && child.keys.size)) break
    let parent = stack[i - 1]
    if (segments[i - 1] === STAR) {
      parent.any = null
    } else {
      parent.keys.delete(segments[i - 1])
    }
  }
  for (let item of stack) item.version++
}

function isContainer(value) {
  return value !== null && typeof value === 'object'
}

function prevChildFrame(prevFrame, key, childNode) {
  if (!prevFrame || !prevFrame.children) return undefined
  let byNode = prevFrame.children.get(key)
  return byNode ? byNode.get(childNode) : undefined
}

// Walk the value along the trie and collect [keys, terminalNode, value]
// hits. A frame computed for the previous value is reused as-is when the
// subtree kept its identity (structural sharing), so unchanged branches —
// including their property getters — are never visited again. Reuse is
// keyed on the same trie node at the same path, so a value moving from one
// path to another is never collapsed by object identity.
function walk(node, value, prevFrame, keys) {
  if (
    prevFrame &&
    prevFrame.node === node &&
    prevFrame.version === node.version &&
    prevFrame.value === value
  ) {
    return prevFrame
  }
  let hits = node.subs ? [[keys, node, value]] : NO_HITS
  let children = null
  if (isContainer(value)) {
    let collect = (key, childNode) => {
      let childFrame = walk(
        childNode,
        value[key],
        prevChildFrame(prevFrame, key, childNode),
        [...keys, key]
      )
      if (!children) children = new Map()
      let byNode = children.get(key)
      if (!byNode) children.set(key, (byNode = new Map()))
      byNode.set(childNode, childFrame)
      if (childFrame.hits.length) {
        hits = hits === NO_HITS ? [...childFrame.hits] : hits.concat(childFrame.hits)
      }
    }
    if (node.keys) {
      for (let [key, childNode] of node.keys) {
        // hasOwn separates a missing key from a key holding `undefined`
        if (Object.hasOwn(value, key)) collect(key, childNode)
      }
    }
    if (node.any) {
      // Object.keys skips holes of sparse arrays: a hole is missing,
      // not `undefined`
      for (let key of Object.keys(value)) collect(key, node.any)
    }
  }
  return { children, hits, node, value, version: node.version }
}

function pathId(keys) {
  // NUL can not appear in a pattern segment, so joined ids never collide
  return keys.join('\u0000')
}

function escapeKey(key) {
  return key.replace(SPECIAL, char => `\\${char}`)
}

function joinPath(keys) {
  return keys.map(escapeKey).join('.')
}

function compareKeys(a, b) {
  let common = Math.min(a.length, b.length)
  for (let i = 0; i < common; i++) {
    if (a[i] === b[i]) continue
    let aNumeric = NUMERIC.test(a[i])
    let bNumeric = NUMERIC.test(b[i])
    if (aNumeric && bNumeric) return Number(a[i]) - Number(b[i])
    if (aNumeric) return -1
    if (bNumeric) return 1
    return a[i] < b[i] ? -1 : 1
  }
  return a.length - b.length
}

function byPath(a, b) {
  return compareKeys(a.keys, b.keys)
}

function diffMatches(prev, next) {
  let added = []
  let removed = []
  let changed = []
  for (let [id, [keys, value]] of next) {
    let old = prev.get(id)
    if (old === undefined) {
      added.push({ keys, path: joinPath(keys), value })
    } else if (!Object.is(old[1], value)) {
      changed.push({ keys, oldValue: old[1], path: joinPath(keys), value })
    }
  }
  for (let [id, [keys, value]] of prev) {
    if (!next.has(id)) removed.push({ keys, path: joinPath(keys), value })
  }
  if (!added.length && !removed.length && !changed.length) return null
  added.sort(byPath)
  removed.sort(byPath)
  changed.sort(byPath)
  return { added, changed, removed }
}

function runDiff(state, value) {
  state.frame = walk(state.root, value, state.frame, [])
  let byNode = new Map()
  for (let [keys, node, hitValue] of state.frame.hits) {
    let list = byNode.get(node)
    if (!list) byNode.set(node, (list = []))
    list.push([keys, hitValue])
  }
  for (let sub of state.subs) {
    let next = new Map()
    for (let [keys, hitValue] of byNode.get(sub.node) || NO_HITS) {
      next.set(pathId(keys), [keys, hitValue])
    }
    // The whole diff is computed before the callback runs. A setKey() from
    // inside the callback is queued as the next independent round and can
    // not mutate the old/new match sets of this round.
    let diff = diffMatches(sub.prev, next)
    sub.prev = next
    if (diff) sub.callback(diff)
  }
}

let states = new WeakMap()

function getState($store) {
  let state = states.get($store)
  if (!state) {
    state = {
      active: false,
      flush: null,
      frame: null,
      queued: NONE,
      root: trieNode(),
      subs: new Set(),
      unbind: null
    }
    // One shared store listener feeds every pattern subscription and takes
    // part in the usual lifecycle (onStart/onStop/onMount, clean()).
    // Re-entrant notifications (a setKey inside a callback, or a nested
    // batch drain) are serialized: each becomes the next independent round.
    state.flush = () => {
      state.queued = $store.value
      if (state.active) return
      state.active = true
      try {
        while (state.queued !== NONE) {
          let value = state.queued
          state.queued = NONE
          runDiff(state, value)
        }
      } finally {
        state.active = false
      }
    }
    states.set($store, state)
  }
  return state
}

/**
 * Watch the deep leaves matched by `pattern` and report every change as a
 * `{ added, changed, removed }` diff with entries sorted by path.
 *
 * The callback fires once immediately with every current match in `added`,
 * and then after every `setKey()`/`set()` that changes the matched set.
 *
 * @param {$store} store Deep map store to watch.
 * @param {string} pattern Dot-separated path pattern, `*` matches one level.
 * @param {(diff: object) => void} callback Diff callback.
 * @returns {() => void} Unbind function.
 */
export function listenPaths($store, pattern, callback) {
  // Throws on invalid patterns before anything is mounted on the store
  let segments = parsePathPattern(pattern)
  let state = getState($store)
  let node = insertPattern(state, segments)
  if (!state.unbind) {
    state.unbind = $store.listen(state.flush)
  }
  let sub = { callback, node, prev: new Map() }
  if (!node.subs) node.subs = new Set()
  node.subs.add(sub)
  state.subs.add(sub)
  state.frame = walk(state.root, $store.value, state.frame, [])
  let added = []
  for (let [keys, hitNode, hitValue] of state.frame.hits) {
    if (hitNode === node) {
      sub.prev.set(pathId(keys), [keys, hitValue])
      added.push({ keys, path: joinPath(keys), value: hitValue })
    }
  }
  added.sort(byPath)
  callback({ added, changed: [], removed: [] })
  let active = true
  return () => {
    if (!active) return
    active = false
    removePattern(state, segments, sub)
    state.subs.delete(sub)
    if (!state.subs.size) {
      state.unbind()
      state.unbind = null
      state.frame = null
      state.root = trieNode()
    }
  }
}
