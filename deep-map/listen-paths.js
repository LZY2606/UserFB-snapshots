const WILDCARD = Symbol('wildcard')
const HAS_OWN = Object.prototype.hasOwnProperty
const NUMERIC = /^\d+$/

function patternError(pattern, reason) {
  return new Error(
    `listenPaths: invalid pattern ${JSON.stringify(pattern)} (${reason})`
  )
}

/**
 * Parse a pattern like `sections.*.items.*.price` into segments.
 * A segment is either a literal key (string) or the WILDCARD symbol.
 * `.` separates segments, `*` matches exactly one level and must be a whole
 * segment (recursive wildcards are not supported), `\` escapes `.`, `*` and
 * `\` itself inside object keys. Invalid patterns are rejected here, before
 * any listener is mounted.
 */
export function parsePathPattern(pattern) {
  if (typeof pattern !== 'string') {
    throw new Error('listenPaths: pattern must be a string')
  }
  if (pattern === '') {
    throw patternError(pattern, 'pattern is empty')
  }
  let segments = []
  let current = ''
  let wildcard = false
  let pushSegment = () => {
    if (wildcard) {
      segments.push(WILDCARD)
    } else {
      if (current === '') {
        throw patternError(pattern, 'empty segment')
      }
      segments.push(current)
    }
    current = ''
    wildcard = false
  }
  for (let i = 0; i < pattern.length; i++) {
    let char = pattern[i]
    if (char === '\\') {
      i += 1
      if (i >= pattern.length) {
        throw patternError(pattern, 'dangling escape at the end')
      }
      let escaped = pattern[i]
      if (escaped !== '.' && escaped !== '*' && escaped !== '\\') {
        throw patternError(pattern, `unsupported escape "\\${escaped}"`)
      }
      if (wildcard) {
        throw patternError(pattern, '"*" must be a whole segment')
      }
      current += escaped
    } else if (char === '.') {
      pushSegment()
    } else if (char === '*') {
      if (wildcard || current !== '') {
        throw patternError(
          pattern,
          '"*" must be a whole segment; recursive wildcards are not supported'
        )
      }
      wildcard = true
    } else {
      if (wildcard) {
        throw patternError(pattern, '"*" must be a whole segment')
      }
      current += char
    }
  }
  pushSegment()
  return segments
}

export function stringifyPathSegments(segments) {
  return segments
    .map(segment => segment.replace(/[\\.*]/g, char => `\\${char}`))
    .join('.')
}

function createTrieNode() {
  return { literal: new Map(), terminals: new Set(), wildcard: null }
}

function isContainer(value) {
  return typeof value === 'object' && value !== null
}

function compareSegments(a, b) {
  let common = Math.min(a.length, b.length)
  for (let i = 0; i < common; i++) {
    let left = a[i]
    let right = b[i]
    if (left === right) continue
    if (NUMERIC.test(left) && NUMERIC.test(right)) {
      // Same-length digit strings compare numerically as strings
      if (left.length !== right.length) return left.length - right.length
    }
    return left < right ? -1 : 1
  }
  return a.length - b.length
}

/**
 * Simultaneous walk of the old and the new value along the shared pattern
 * trie. Branches kept identical by structural sharing (`old === new` at the
 * same path) are never descended into. Existence is tracked separately from
 * the value so that an explicit `undefined` is not confused with a missing
 * key, and sparse array holes count as missing.
 */
function walk(
  node,
  path,
  oldValue,
  newValue,
  oldExists,
  newExists,
  results,
  onlySub
) {
  if (node.terminals.size) {
    let kind
    if (oldExists && newExists) {
      if (!Object.is(oldValue, newValue)) kind = 'changed'
    } else if (newExists) {
      kind = 'added'
    } else {
      kind = 'removed'
    }
    if (kind) {
      for (let sub of node.terminals) {
        if (onlySub && sub !== onlySub) continue
        let result = results.get(sub)
        if (!result) {
          results.set(sub, (result = { added: [], changed: [], removed: [] }))
        }
        let entry = { segments: [...path] }
        if (kind === 'changed') {
          entry.oldValue = oldValue
          entry.value = newValue
        } else {
          entry.value = kind === 'added' ? newValue : oldValue
        }
        result[kind].push(entry)
      }
    }
  }
  if (oldExists === newExists && oldValue === newValue) return
  let oldBranch = oldExists && isContainer(oldValue) ? oldValue : null
  let newBranch = newExists && isContainer(newValue) ? newValue : null
  if (!oldBranch && !newBranch) return
  for (let [key, child] of node.literal) {
    path.push(key)
    walk(
      child,
      path,
      oldBranch ? oldBranch[key] : undefined,
      newBranch ? newBranch[key] : undefined,
      oldBranch ? HAS_OWN.call(oldBranch, key) : false,
      newBranch ? HAS_OWN.call(newBranch, key) : false,
      results,
      onlySub
    )
    path.pop()
  }
  if (node.wildcard) {
    let keys = []
    let seen = new Set()
    if (oldBranch) {
      for (let key of Object.keys(oldBranch)) {
        if (!seen.has(key)) {
          seen.add(key)
          keys.push(key)
        }
      }
    }
    if (newBranch) {
      for (let key of Object.keys(newBranch)) {
        if (!seen.has(key)) {
          seen.add(key)
          keys.push(key)
        }
      }
    }
    for (let key of keys) {
      path.push(key)
      walk(
        node.wildcard,
        path,
        oldBranch ? oldBranch[key] : undefined,
        newBranch ? newBranch[key] : undefined,
        oldBranch ? HAS_OWN.call(oldBranch, key) : false,
        newBranch ? HAS_OWN.call(newBranch, key) : false,
        results,
        onlySub
      )
      path.pop()
    }
  }
}

function buildDiff(result) {
  let groups = {}
  for (let kind of ['added', 'removed', 'changed']) {
    let entries = result[kind]
    entries.sort((a, b) => compareSegments(a.segments, b.segments))
    groups[kind] = Object.freeze(
      entries.map(entry => {
        let path = stringifyPathSegments(entry.segments)
        return Object.freeze(
          kind === 'changed'
            ? { oldValue: entry.oldValue, path, value: entry.value }
            : { path, value: entry.value }
        )
      })
    )
  }
  return Object.freeze(groups)
}

function dispatchDiff(index, oldRoot, newRoot) {
  if (!index.subs.size) return
  let results = new Map()
  walk(index.root, [], oldRoot, newRoot, true, true, results, null)
  if (!results.size) return
  // Snapshot: callbacks may subscribe or unbind re-entrantly
  for (let [sub, result] of [...results]) {
    if (!index.subs.has(sub)) continue
    sub.callback(buildDiff(result))
  }
}

let indexes = new WeakMap()

function getIndex($store) {
  let index = indexes.get($store)
  if (!index) {
    index = {
      root: createTrieNode(),
      store: $store,
      subs: new Set(),
      unbindStore: null
    }
    indexes.set($store, index)
  }
  return index
}

function attach(index) {
  if (!index.unbindStore) {
    // One store listener per store, shared by every pattern subscription.
    // Goes through the regular listen() so mount/stop lifecycle hooks apply.
    index.unbindStore = index.store.listen((value, oldValue) => {
      dispatchDiff(index, oldValue, value)
    })
  }
}

function detachIfIdle(index) {
  if (!index.subs.size && index.unbindStore) {
    index.unbindStore()
    index.unbindStore = null
  }
}

/**
 * Subscribe to the set of deep fields matched by `pattern`. The callback
 * receives a frozen `{ added, removed, changed }` diff, each group sorted
 * stably by path. The current match set is emitted as `added` on subscribe;
 * later rounds are computed from the old/new values of every notification,
 * so both setKey() and whole-value set() are supported. Writes inside the
 * callback start a new, independent diff round.
 */
export function listenPaths($store, pattern, callback) {
  // Throws on invalid patterns before anything is mounted
  let segments = parsePathPattern(pattern)
  if (typeof callback !== 'function') {
    throw new Error('listenPaths: callback must be a function')
  }
  let index = getIndex($store)
  let sub = { callback, chain: null, segments }

  // Register into the compiled prefix trie shared by all subscriptions
  let node = index.root
  let chain = [node]
  for (let segment of segments) {
    if (segment === WILDCARD) {
      if (!node.wildcard) node.wildcard = createTrieNode()
      node = node.wildcard
    } else {
      let child = node.literal.get(segment)
      if (!child) node.literal.set(segment, (child = createTrieNode()))
      node = child
    }
    chain.push(node)
  }
  node.terminals.add(sub)
  sub.chain = chain
  index.subs.add(sub)
  attach(index)

  let unbound = false
  let unbind = () => {
    if (unbound) return
    unbound = true
    index.subs.delete(sub)
    // Prune only trie nodes that no longer serve any other pattern
    let subChain = sub.chain
    subChain[subChain.length - 1].terminals.delete(sub)
    for (let depth = subChain.length - 1; depth > 0; depth--) {
      let current = subChain[depth]
      if (current.terminals.size || current.wildcard || current.literal.size) {
        break
      }
      let parent = subChain[depth - 1]
      let segment = sub.segments[depth - 1]
      if (segment === WILDCARD) {
        parent.wildcard = null
      } else {
        parent.literal.delete(segment)
      }
    }
    sub.chain = null
    detachIfIdle(index)
  }

  // Emit the current match set as the initial `added` round
  let initial = new Map()
  walk(index.root, [], undefined, $store.value, false, true, initial, sub)
  if (initial.size) {
    sub.callback(buildDiff(initial.get(sub)))
  }
  return unbind
}
