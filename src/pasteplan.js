import {Fragment} from "./fragment"
import {Slice} from "./replace"

// # Constrained paste planning (`Node.planPaste`)
//
// The planner closes a slice's open shells with schema-generated
// default nodes, may wrap its contiguous top-level content, splits host
// textblocks/ancestors to make room, and joins matching open shells onto
// host ancestors. Inputs are never mutated. Every ready result is
// replayed through the existing `Node.replace` and exposed as
// `replacement`.
//
// The result document is assembled as a parallel tree of `PN` nodes,
// which carry provenance (slice-content offsets for original nodes) so
// that the integer boundary map can be derived in one ordered walk.

const FILL = "fill", WRAP = "wrap", SPLIT = "split", JOIN = "join"
const KIND_RANK = {[FILL]: 0, [WRAP]: 1, [SPLIT]: 2, [JOIN]: 3}
const ORIG = "orig", HOST = "host"

class Failure {
  constructor(reason) { this.status = "unplaceable"; this.reason = reason }
}

// Parallel annotated node. `src` is the [from, to] range inside
// slice.content for original nodes, null otherwise. `anchor` is the
// slice.content boundary a generated subtree is attached to. `id` is
// stable across clones so positions can be keyed to node identities.
let pnSeq = 0
class PN {
  constructor(type, attrs, marks, kind, src, children = [], text = null, anchor = null) {
    this.id = ++pnSeq
    this.type = type
    this.attrs = attrs
    this.marks = marks
    this.kind = kind // "orig" | "fill" | "wrap" | "host"
    this.src = src
    this.children = children || []
    this.text = text
    this.joined = false
    this.anchor = anchor
  }
  get isText() { return this.type.isText }
  get isLeaf() { return this.type.isLeaf }
  get nodeSize() {
    if (this.isText) return this.text ? this.text.length : 0
    if (this.isLeaf) return 1
    let kids = this.children || []
    if (this.joined) { // shell tokens disappear into the seam
      let size = 0
      for (let c of kids) size += c.nodeSize
      return size
    }
    let size = 2
    for (let c of kids) size += c.nodeSize
    return size
  }
  // Real nodes this PN contributes. A joined shell contributes its
  // children directly (its own tokens vanish at the seam).
  emitNodes(schema) {
    if (this.joined) return this.children.flatMap(c => c.emitNodes(schema))
    if (this.isText) return this.text ? [schema.text(this.text, this.marks)] : []
    let content = Fragment.from(this.children.flatMap(c => c.emitNodes(schema)))
    return [this.type.create(this.attrs, content, this.marks)]
  }
  toNode(schema) {
    return this.emitNodes(schema)[0]
  }
}

// --- finite enumeration over the content automata -------------------

// Every simple (no repeated DFA state) path of generatable nodes that
// allows `frag` to be matched right afterwards.
function fillsBefore(match, frag) {
  let out = []
  let search = (cur, types, seen) => {
    if (cur.matchFragment(frag)) out.push(types.slice())
    for (let i = 0; i < cur.next.length; i += 2) {
      let type = cur.next[i], next = cur.next[i + 1]
      if (type.isText || type.hasRequiredAttrs() || seen.has(next)) continue
      seen.add(next)
      search(next, types.concat(type), seen)
      seen.delete(next)
    }
  }
  search(match, [], new Set([match]))
  return out
}

// Every simple path of generatable nodes from `match` to a valid end.
function fillsToEnd(match) {
  let out = []
  let search = (cur, types, seen) => {
    if (cur.validEnd) out.push(types.slice())
    for (let i = 0; i < cur.next.length; i += 2) {
      let type = cur.next[i], next = cur.next[i + 1]
      if (type.isText || type.hasRequiredAttrs() || seen.has(next)) continue
      seen.add(next)
      search(next, types.concat(type), seen)
      seen.delete(next)
    }
  }
  search(match, [], new Set([match]))
  return out
}

// Build the smallest valid node of `type` using only generatable
// (default-attribute) descendants. The search runs over the finite set
// of content-match states rather than recursing structurally, so even
// recursive content expressions terminate instead of looping forever.
// Returns null when no finite completion exists (pure recursion with no
// leaf), which makes the slice unplaceable rather than fabricating one.
let minimalCache = new WeakMap()
function minimalNode(type, visiting = new Set()) {
  if (type.isLeaf) return type.create()
  let cached = minimalCache.get(type)
  if (cached) return cached
  if (visiting.has(type)) return null
  visiting.add(type)
  let path = shortestGeneratablePath(type.contentMatch)
  if (!path) { visiting.delete(type); return null }
  let children = []
  for (let t of path) {
    let child = minimalNode(t, visiting)
    if (!child) { visiting.delete(type); return null }
    children.push(child)
  }
  visiting.delete(type)
  let node = type.create(null, Fragment.from(children))
  minimalCache.set(type, node)
  return node
}

// Shortest sequence of generatable node types leading from `match` to a
// valid end state. BFS over DFA states guarantees termination on
// recursive content expressions.
function shortestGeneratablePath(start) {
  if (start.validEnd) return []
  let queue = [{match: start, path: []}]
  let seen = new Set([start])
  while (queue.length) {
    let {match, path} = queue.shift()
    for (let i = 0; i < match.next.length; i += 2) {
      let type = match.next[i], next = match.next[i + 1]
      if (type.isText || type.hasRequiredAttrs() || seen.has(next)) continue
      let np = path.concat(type)
      if (next.validEnd) return np
      seen.add(next)
      queue.push({match: next, path: np})
    }
  }
  return null
}

function makeNodes(types) {
  let nodes = []
  for (let type of types) {
    let path = shortestGeneratablePath(type.contentMatch)
    if (!path) return null
    let kids = []
    for (let t of path) {
      let child = minimalNode(t)
      if (!child) return null
      kids.push(child)
    }
    let node = type.create(null, Fragment.from(kids))
    if (!node) return null
    nodes.push(node)
  }
  return nodes
}

// All {before, after} default-fill pairs completing `node`.
function fillPairs(node) {
  let pairs = []
  for (let beforeTypes of fillsBefore(node.type.contentMatch, node.content)) {
    let beforeNodes = makeNodes(beforeTypes)
    if (!beforeNodes) continue
    let before = Fragment.from(beforeNodes)
    let mid = node.type.contentMatch.matchFragment(before).matchFragment(node.content)
    if (!mid) continue
    for (let afterTypes of fillsToEnd(mid)) {
      let afterNodes = makeNodes(afterTypes)
      if (afterNodes) pairs.push({before, after: Fragment.from(afterNodes)})
    }
  }
  return pairs
}

// Every simple wrapping path allowing a node of `target` at `match`.
function wrappingPaths(match, target) {
  let out = []
  let walk = (cur, types, seen) => {
    if (cur.matchType(target)) out.push(types.slice())
    for (let i = 0; i < cur.next.length; i += 2) {
      let type = cur.next[i], next = cur.next[i + 1]
      if (type.isLeaf || type.hasRequiredAttrs() || seen.has(type.name)) continue
      if (!types.length || next.validEnd) {
        seen.add(type.name)
        walk(type.contentMatch, types.concat(type), seen)
        seen.delete(type.name)
      }
    }
  }
  walk(match, [], new Set())
  return out
}

// --- PN construction -------------------------------------------------

// Mirror a real (closed) original node and all its descendants,
// advancing `srcCursor` over the node's start token, children and end
// token so nested src ranges are correct slice.content offsets.
function mirrorOrig(node, srcCursor) {
  let a = srcCursor.v
  if (node.isText) {
    srcCursor.v = a + node.nodeSize
    return new PN(node.type, node.attrs, node.marks, ORIG, [a, a + node.nodeSize], [], node.text)
  }
  if (node.isLeaf) {
    srcCursor.v = a + 1
    return new PN(node.type, node.attrs, node.marks, ORIG, [a, a + 1], [])
  }
  srcCursor.v = a + 1 // start token
  let children = []
  node.content.forEach(child => children.push(mirrorOrig(child, srcCursor)))
  let pn = new PN(node.type, node.attrs, node.marks, ORIG, [a, a + node.nodeSize], children)
  srcCursor.v = a + node.nodeSize // end token
  return pn
}

// Mirror a generated (fill/wrap) real node, tagging the whole subtree.
function mirrorGenerated(node, kind, anchor = null) {
  let children = []
  if (!node.isText && !node.isLeaf)
    node.content.forEach(child => children.push(mirrorGenerated(child, kind, anchor)))
  return new PN(node.type, node.attrs, node.marks, kind, null, children,
                node.isText ? node.text : null, anchor)
}

// First/last original source boundary represented in a PN forest.
function firstSrc(forest) {
  for (let pn of walk(forest)) if (pn.src) return pn.src[0]
  return null
}
function lastSrc(forest) {
  let last = null
  for (let pn of walk(forest)) if (pn.src) last = pn.src[1]
  return last
}

// Close the slice into a PN forest (slice.content top-level children),
// applying the chosen fill pairs. `lf`/`rf` are indexed by shell level.
// The shared cursor walks slice.content offsets including every token.
function closeSlice(slice, lf, rf) {
  let cursor = {v: 0}

  // Mirror a fully closed original node (consumes all its tokens).
  let mirrorClosed = node => mirrorOrig(node, cursor)

  // Mirror generated default content, anchoring it to a source boundary.
  let gen = (node, anchor) => mirrorGenerated(node, FILL, anchor)

  // Build the PN for a node that is open on `openLeft`/`openRight`
  // sides (each is the remaining open depth through this node, or 0).
  let buildNode = (node, openLeft, openRight, level) => {
    let a = cursor.v
    cursor.v = a + 1 // start token
    let kids = buildFrag(node.content, openLeft ? openLeft - 1 : 0,
                         openRight ? openRight - 1 : 0, level + 1)
    let anchorL = firstSrc(kids), anchorR = lastSrc(kids)
    let out = []
    if (openLeft)
      for (let fill of lf[level].before.content) out.push(gen(fill, anchorL))
    out.push(...kids)
    if (openRight)
      for (let fill of rf[level].after.content) out.push(gen(fill, anchorR))
    else if (openLeft)
      for (let fill of lf[level].after.content) out.push(gen(fill, anchorR))
    let b = cursor.v + 1 // end token
    cursor.v = b
    return new PN(node.type, node.attrs, node.marks, ORIG, [a, b], out)
  }

  // Build PNs for every child of an open shell's content fragment.
  let buildFrag = (frag, openLeft, openRight, level) => {
    if (openLeft == 0 && openRight == 0) {
      let out = []
      frag.forEach(node => out.push(mirrorClosed(node)))
      return out
    }
    let out = []
    let firstIdx = 0, lastIdx = frag.childCount - 1
    let shared = openLeft > 0 && openRight > 0 && firstIdx == lastIdx
    frag.forEach((node, i) => {
      if (i == firstIdx && openLeft > 0) {
        out.push(buildNode(node, openLeft, shared ? openRight : 0, level))
      } else if (i == lastIdx && openRight > 0 && !shared) {
        out.push(buildNode(node, 0, openRight, level))
      } else {
        out.push(mirrorClosed(node))
      }
    })
    return out
  }

  return buildFrag(slice.content, slice.openStart, slice.openEnd, 0)
}

// Shell chains (outer-first) of the slice.
function shellChains(slice) {
  let left = [], right = [], content = slice.content
  for (let i = 0; i < slice.openStart; i++) { left.push(content.firstChild); content = content.firstChild.content }
  content = slice.content
  for (let i = 0; i < slice.openEnd; i++) { right.push(content.lastChild); content = content.lastChild.content }
  return {left, right}
}

function sameMarkup(a, b) {
  return a.type == b.type && a.hasMarkup(b.type, b.attrs, b.marks)
}

// PN mirror of an unchanged host node.
function mirrorHost(node) {
  let kids = []
  if (!node.isText && !node.isLeaf) node.content.forEach(c => kids.push(mirrorHost(c)))
  return new PN(node.type, node.attrs, node.marks, HOST, null, kids,
                node.isText ? node.text : null)
}

// Find the PN for a shell node via its src start.
function findBySrc(forest, srcStart) {
  for (let pn of walk(forest)) if (pn.src && pn.src[0] == srcStart) return pn
  return null
}
function* walk(forest) {
  for (let pn of forest) {
    yield pn
    if (pn.children.length) yield* walk(pn.children)
  }
}

// Mark joining shells in a PN forest. The shell PNs stay in the tree
// (so their source tokens keep a result position, the seam) but flatten
// to their children when real nodes are emitted.
function markJoins(forest, joinSrcStarts) {
  let mark = list => {
    for (let pn of list) {
      if (pn.src && joinSrcStarts.has(pn.src[0])) pn.joined = true
      if (pn.children.length) mark(pn.children)
    }
  }
  mark(forest)
  return forest
}

// --- ranking helpers -------------------------------------------------

function declarationIndex(schema) {
  let map = Object.create(null), i = 0
  schema.spec.nodes.forEach(name => { map[name] = i++ })
  return map
}

function countNew(forest) {
  let n = 0
  for (let pn of walk(forest))
    if (pn.kind == FILL || pn.kind == WRAP) n++
  return n
}

function typeSequence(forest, indexOf) {
  let out = []
  for (let pn of walk(forest))
    if (pn.kind == FILL || pn.kind == WRAP) out.push(indexOf[pn.type.name])
  return out
}

function canonicalJSON(value) {
  if (value === null || typeof value != "object") return JSON.stringify(value)
  if (Array.isArray(value)) return "[" + value.map(canonicalJSON).join(",") + "]"
  let keys = Object.keys(value).sort()
  return "{" + keys.map(k => JSON.stringify(k) + ":" + canonicalJSON(value[k])).join(",") + "}"
}

// --- main entry ------------------------------------------------------

// Validate the slice's stated open depths: each side must descend
// through that many nested non-leaf nodes. A slice that violates this
// (the documented Slice precondition) is rejected rather than crashing.
function invalidOpenDepth(slice) {
  let depthOn = (frag, side) => {
    let depth = 0, content = frag
    for (;;) {
      let node = side < 0 ? content.firstChild : content.lastChild
      if (!node || node.isLeaf) break
      depth++
      content = node.content
    }
    return depth
  }
  if (depthOn(slice.content, -1) < slice.openStart)
    return "slice openStart exceeds its nested node depth"
  if (depthOn(slice.content, 1) < slice.openEnd)
    return "slice openEnd exceeds its nested node depth"
  return null
}

export function planPaste(doc, from, to, slice) {
  if (!(slice instanceof Slice)) return new Failure("slice must be a Slice")
  if (from > to || from < 0 || to > doc.content.size) return new Failure("position out of range")
  let depthError = invalidOpenDepth(slice)
  if (depthError) return new Failure(depthError)
  let $from, $to
  try { $from = doc.resolve(from); $to = doc.resolve(to) }
  catch (e) { return new Failure(e.message) }

  let schema = doc.type.schema
  let {left: leftShells, right: rightShells} = shellChains(slice)
  let leftOpts = leftShells.map(fillPairs), rightOpts = rightShells.map(fillPairs)
  if (leftOpts.some(o => !o.length) || rightOpts.some(o => !o.length))
    return new Failure("open shell cannot be completed with schema default nodes")

  // Host chains root -> parent.
  let hostL = [], hostR = []
  for (let d = 0; d <= $from.depth; d++) hostL.push($from.node(d))
  for (let d = 0; d <= $to.depth; d++) hostR.push($to.node(d))

  // Join eligibility per shell level (outer-first). Shell level `i`
  // pairs with the host node at depth `d - openDepth + 1 + i`, mirroring
  // how `Node.replace` joins open nodes onto their same-depth hosts. An
  // isolating ancestor, markup mismatch, incompatible content, or a
  // missing host level blocks the join — the shell is then retained and
  // completed instead.
  let joinLeft = leftShells.map((shell, i) => {
    let level = $from.depth - slice.openStart + 1 + i
    let host = hostL[level]
    return level >= 0 && !!host && !host.type.spec.isolating && sameMarkup(shell, host) &&
      shell.type.compatibleContent(host.type)
  })
  let joinRight = rightShells.map((shell, i) => {
    let level = $to.depth - slice.openEnd + 1 + i
    let host = hostR[level]
    return level >= 0 && !!host && !host.type.spec.isolating && sameMarkup(shell, host) &&
      shell.type.compatibleContent(host.type)
  })
  // Inner shells only join when every outer shell on the side joins.
  for (let i = 1; i < joinLeft.length; i++) if (!joinLeft[i - 1]) joinLeft[i] = false
  for (let i = 1; i < joinRight.length; i++) if (!joinRight[i - 1]) joinRight[i] = false

  let candidates = []
  // Cartesian product of per-level fill options, keeping left and right
  // arrays aligned to their own shell-chain depths.
  let lfChoices = leftOpts.length ? leftOpts : [[null]]
  let rfChoices = rightOpts.length ? rightOpts : [[null]]
  let lfProduct = [[]]
  for (let options of lfChoices) {
    lfProduct = lfProduct.flatMap(acc => options.map(o => acc.concat([o])))
  }
  let rfProduct = [[]]
  for (let options of rfChoices) {
    rfProduct = rfProduct.flatMap(acc => options.map(o => acc.concat([o])))
  }

  for (let lfRaw of lfProduct) for (let rfRaw of rfProduct) {
    let lf = lfRaw.filter(x => x), rf = rfRaw.filter(x => x)
    let candidate = buildCandidate(doc, $from, $to, slice, lf, rf,
                                   joinLeft, joinRight, leftShells, rightShells)
    if (candidate instanceof Failure) continue
    candidates.push(candidate)
  }
  if (!candidates.length) return new Failure("no valid placement exists for the slice")

  let indexOf = declarationIndex(schema)
  candidates.sort((a, b) => compareCandidates(a, b, indexOf))
  return finalize(candidates[0], doc, from, to, slice, schema)
}

// Lexicographic comparison of two integer sequences (schema declaration
// indices), element by element rather than as comma-joined strings.
function compareSequences(a, b) {
  let n = Math.min(a.length, b.length)
  for (let i = 0; i < n; i++) {
    if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1
  }
  return a.length - b.length
}

function compareCandidates(a, b, indexOf) {
  let byCount = a.newCount - b.newCount
  if (byCount) return byCount
  let bySplit = a.splitCount - b.splitCount
  if (bySplit) return bySplit
  let bySeq = compareSequences(typeSequence([a.forest], indexOf),
                               typeSequence([b.forest], indexOf))
  if (bySeq) return bySeq
  let byJoin = a.joinCount - b.joinCount
  if (byJoin) return byJoin
  let ja = canonicalJSON(a.doc.toJSON()), jb = canonicalJSON(b.doc.toJSON())
  return ja < jb ? -1 : ja > jb ? 1 : 0
}

// One fixed fill choice; search wrapping + insertion level inside.
function buildCandidate(doc, $from, $to, slice, lf, rf,
                        joinLeft, joinRight, leftShells, rightShells) {
  let closed = closeSlice(slice, lf, rf)

  // src starts of shells that will join.
  let joinStarts = new Set()
  leftShells.forEach((shell, i) => { if (joinLeft[i]) joinStarts.add(shellSrcStart(slice, true, i)) })
  rightShells.forEach((shell, i) => { if (joinRight[i]) joinStarts.add(shellSrcStart(slice, false, i)) })

  let attempts = []

  for (let level = $from.depth; level >= 0; level--) {
    let host = $from.node(level)
    if (host.type.isTextblock) continue
    let idx = $from.index(level)
    // Mark joins: joined shells stay in the PN tree but flatten on emit.
    let flat = markJoins(cloneForest(closed), joinStarts)
    let targetPN = flat[0]
    while (targetPN && targetPN.joined) targetPN = targetPN.children[0]
    let targetType = targetPN && targetPN.type
    if (!targetType) continue
    let paths = wrappingPaths(host.contentMatchAt(idx), targetType)
    for (let path of paths) {
      let forest = cloneForest(flat)
      let ok = true
      for (let i = path.length - 1; i >= 0; i--) {
        let inner = emitFragment(forest, doc.type.schema)
        // The wrapping path guarantees the wrapper validEnds after the
        // wrapped content, so construct directly without the recursive
        // createAndFill (which can loop on recursive content).
        let node = path[i].create(null, inner)
        if (!path[i].validContent(node.content)) { ok = false; break }
        let wpn = mirrorGenerated(node, WRAP, firstSrc(forest))
        // The wrapper's default-generated descendants keep their tag,
        // but the original subtree must replace the placeholder content.
        wpn.children = forest
        forest = [wpn]
      }
      if (!ok) continue
      let realFrag = emitFragment(forest, doc.type.schema)
      if (!host.canReplace(idx, idx, realFrag)) continue
      let built = assemble(doc, $from, $to, slice, forest, closed, joinStarts,
                           level, lf, rf, joinLeft, joinRight)
      if (!(built instanceof Failure)) attempts.push(built)
    }

    // Per-item wrapping fallback: when no single wrapper can hold the
    // whole contiguous fragment, wrap each top-level node on its own.
    let perItem = wrapEach(cloneForest(flat), host, idx, doc.type.schema)
    if (perItem) {
      let built = assemble(doc, $from, $to, slice, perItem, closed, joinStarts,
                           level, lf, rf, joinLeft, joinRight)
      if (!(built instanceof Failure)) attempts.push(built)
    }
  }
  // Inline content into the parent textblock.
  if ($from.parent.isTextblock && $from.sameParent($to)) {
    let flat = markJoins(cloneForest(closed), joinStarts)
    let realFrag = emitFragment(flat, doc.type.schema)
    if (realFrag.content.every(n => n.isInline) &&
        $from.parent.canReplace($from.index(), $from.index(), realFrag)) {
      let built = assemble(doc, $from, $to, slice, flat, closed, joinStarts,
                           $from.depth, lf, rf, joinLeft, joinRight)
      if (!(built instanceof Failure)) attempts.push(built)
    }
  }
  if (!attempts.length) return new Failure("content cannot be placed at the insertion point")
  let indexOf = declarationIndex(doc.type.schema)
  return attempts.slice().sort((a, b) => compareCandidates(a, b, indexOf))[0]
}

function cloneForest(forest) {
  let clone = pn => {
    let c = new PN(pn.type, pn.attrs, pn.marks, pn.kind, pn.src ? pn.src.slice() : null,
                   pn.children.map(clone), pn.text, pn.anchor)
    c.id = pn.id // preserve stable identity
    c.joined = pn.joined
    return c
  }
  return forest.map(clone)
}

// Collect the real nodes emitted by a PN forest (joined shells flatten).
function emitFragment(forest, schema) {
  return Fragment.from(forest.flatMap(pn => pn.emitNodes(schema)))
}

// Wrap each top-level PN of `flat` individually so the host accepts the
// sequence even when no single wrapper can hold the whole fragment.
// Returns a new forest, or null when any node cannot be wrapped.
function wrapEach(flat, host, idx, schema) {
  let out = [], ok = true
  for (let pn of flat) {
    let type = pn
    while (type && type.joined) type = type.children[0]
    if (!type) { ok = false; break }
    let paths = wrappingPaths(host.contentMatchAt(idx), type.type)
    let path = paths.find(p => p.length > 0) || paths.find(p => p.length === 0)
    if (!path) { ok = false; break }
    let forest = [pn]
    for (let i = path.length - 1; i >= 0; i--) {
      let inner = emitFragment(forest, schema)
      let node = path[i].create(null, inner)
      if (!path[i].validContent(node.content)) { ok = false; break }
      let wpn = mirrorGenerated(node, WRAP, firstSrc(forest))
      wpn.children = forest
      forest = [wpn]
    }
    if (!ok) break
    out.push(...forest)
  }
  if (!ok) return null
  let realFrag = emitFragment(out, schema)
  return host.canReplace(idx, idx, realFrag) ? out : null
}

// src offset of a shell token on one side.
function shellSrcStart(slice, left, level) {
  if (left) {
    let pos = 0, content = slice.content
    for (let i = 0; i < level; i++) { pos += 1; content = content.firstChild.content }
    return pos
  }
  let content = slice.content, end = slice.content.size
  for (let i = 0; i < level; i++) { end -= 1; content = content.lastChild.content }
  return end - content.lastChild.nodeSize
}

// Assemble the full result PN tree for a fixed insertion level.
function assemble(doc, $from, $to, slice, middle, closedForest, joinStarts,
                  insertLevel, lf, rf, joinLeft, joinRight) {
  let d = $from.depth
  let repairs = []
  let splitCount = 0

  // Fill repairs (from the closed forest) with PN references.
  for (let pn of walk(closedForest))
    if (pn.kind == FILL) repairs.push({kind: FILL, pn})
  for (let pn of walk(middle))
    if (pn.kind == WRAP) repairs.push({kind: WRAP, pn})
  for (let pn of walk(middle))
    if (pn.joined) repairs.push({kind: JOIN, pn})

  let root = mirrorHost(doc)
  let carrierLeftPN = null, carrierRightPN = null

  if (insertLevel == d) {
    // Replace inside the parent node directly.
    let parentPN = locate(root, $from.path, d)
    let host = $from.parent
    let left = host.content.cut(0, $from.parentOffset)
    let right = host.content.cut($to.parentOffset)
    let kids = []
    left.forEach(n => kids.push(mirrorHost(n)))
    kids.push(...middle)
    right.forEach(n => kids.push(mirrorHost(n)))
    parentPN.children = kids
  } else {
    // Split textblock + ancestors between insertLevel+1 and d.
    if (pathHasIsolating($from, insertLevel))
      return new Failure("insertion would cross an isolating ancestor")
    let parent = $from.parent
    let leftText = parent.copy(parent.content.cut(0, $from.parentOffset))
    let rightText = parent.copy(parent.content.cut($to.parentOffset))
    let leftPN = mirrorHost(leftText)
    let rightPN = mirrorHost(rightText)
    repairs.push({kind: SPLIT, pn: leftPN})
    splitCount++
    for (let level = d - 1; level > insertLevel; level--) {
      let host = $from.node(level), idx = $from.index(level)
      let lKids = [], rKids = []
      host.content.cutByIndex(0, idx).forEach(n => lKids.push(mirrorHost(n)))
      lKids.push(leftPN)
      leftPN = new PN(host.type, host.attrs, host.marks, HOST, null, lKids)
      rKids.push(rightPN)
      host.content.cutByIndex(idx + 1).forEach(n => rKids.push(mirrorHost(n)))
      rightPN = new PN(host.type, host.attrs, host.marks, HOST, null, rKids)
      repairs.push({kind: SPLIT, pn: leftPN})
      splitCount++
    }
    carrierLeftPN = leftPN
    carrierRightPN = rightPN
    let topHost = $from.node(insertLevel), idx = $from.index(insertLevel)
    let topPN = locate(root, $from.path, insertLevel)
    let kids = []
    topHost.content.cutByIndex(0, idx).forEach(n => kids.push(mirrorHost(n)))
    kids.push(leftPN, ...middle, rightPN)
    topHost.content.cutByIndex(idx + 1).forEach(n => kids.push(mirrorHost(n)))
    topPN.children = kids
  }

  let result = root.toNode(doc.type.schema)
  try { result.check() }
  catch (e) { return new Failure("planned document fails check: " + e.message) }

  return {doc: result, forest: root, middle, repairs, splitCount,
          newCount: countNew([root]), joinCount: joinStarts.size,
          joinStarts, slice, insertLevel, depth: d,
          carrierLeftPN, carrierRightPN,
          origFrom: $from.pos, origTo: $to.pos}
}

function pathHasIsolating($pos, belowLevel) {
  for (let level = belowLevel + 1; level <= $pos.depth; level++)
    if ($pos.node(level).type.spec.isolating) return true
  return false
}

// Find the PN corresponding to host node `level` via the resolved
// path. Node at depth `d` sits at index `path[(d-1)*3+1]` inside its
// parent (the position's own insertion index is one past the end at a
// boundary and must not be used to locate the node itself).
function locate(root, path, level) {
  let pn = root
  for (let d = 1; d <= level; d++) {
    let index = path[(d - 1) * 3 + 1]
    pn = pn.children[index]
  }
  return pn
}

// Build a nested carrier chain of the host nodes between insertLevel+1
// and depth d, surrounding the innermost textblock. For a zero-width
// range the innermost textblock is empty (`replace` keeps all host
// context, so any carrier text would duplicate it). For a non-empty
// selection it holds the host text on the selected side, which
// `replace` removes from the host and restores from the carrier.
function buildCarrier(orig, pos, insertLevel, d, left, zeroWidth) {
  let $p = orig.resolve(pos)
  if (!$p.parent.isTextblock) return null
  let inner
  if (zeroWidth) inner = Fragment.empty
  else inner = left ? $p.parent.content.cut(0, $p.parentOffset)
                    : $p.parent.content.cut($p.parentOffset)
  let node = $p.parent.copy(inner)
  for (let level = d - 1; level > insertLevel; level--)
    node = $p.node(level).copy(Fragment.from(node))
  return node
}

// Construct the legal (range, slice) that replays this assembly. The
// slice is cut from the already-built result document so that host
// split carriers and joining shell tokens are represented exactly, and
// every candidate is verified against `Node.replace`.
function buildReplay(orig, candidate, positions) {
  let {forest, insertLevel, depth: d, carrierLeftPN, carrierRightPN,
       origFrom, origTo, middle, joinStarts} = candidate

  let tryOne = (from, to, frag, openStart, openEnd) => {
    if (openStart < 0 || openEnd < 0) return null
    let slice = new Slice(frag, openStart, openEnd)
    let replayed
    try { replayed = orig.replace(from, to, slice) }
    catch (e) { return null }
    return replayed.eq(candidate.doc) ? {from, to, slice} : null
  }

  let result = candidate.doc

  // Primary construction for a host split: cut the region spanning the
  // two carrier chains out of the result; its natural open depth is the
  // number of split ancestor levels.
  if (insertLevel < d && carrierLeftPN && carrierRightPN) {
    // A host split replays through the range with two carrier chains
    // around the real middle fragment. For a zero-width range the
    // carriers are empty (`replace` keeps all host context); for a
    // selection they carry the removed host text on each side.
    let k = d - insertLevel
    let zeroWidth = origFrom == origTo
    let leftCarrier = buildCarrier(orig, origFrom, insertLevel, d, true, zeroWidth)
    let rightCarrier = buildCarrier(orig, origTo, insertLevel, d, false, zeroWidth)
    if (leftCarrier && rightCarrier) {
      let middleNodes = emitFragment(middle, orig.type.schema)
      let content = Fragment.from(leftCarrier)
        .append(middleNodes)
        .append(Fragment.from(rightCarrier))
      let hit = tryOne(origFrom, origTo, content, k, k)
      if (hit) return hit
    }
  }

  // Direct placement (no split), no joins: the closed middle fragment.
  if (!joinStarts.size) {
    let flat = emitFragment(middle, orig.type.schema)
    let hit = tryOne(origFrom, origTo, flat, 0, 0)
    if (hit) return hit
  }

  // Generic fallback: search the changed region over ancestor-bounded
  // ranges and every feasible open depth until a replay reproduces the
  // planned document.
  return searchReplay(orig, candidate, positions, tryOne)
}

// Finite search for a replay when the primary construction does not
// apply (e.g. joining shells combined with a host split).
function searchReplay(orig, candidate, positions, tryOne) {
  let result = candidate.doc
  let firstB = firstChangedPos(orig, candidate.forest)
  let lastB = lastChangedPos(orig, candidate.forest)
  let delta = result.content.size - orig.content.size
  let baseA = Math.min(firstB, orig.content.size)
  let baseEndA = Math.max(0, Math.min(lastB - delta, orig.content.size))
  let $a = orig.resolve(baseA)

  let rangeCandidates = [[baseA, baseEndA]]
  for (let level = 1; level <= $a.depth; level++) {
    let from = $a.before(level)
    let to = Math.min(from + (lastB - firstB) + Math.max(0, delta), orig.content.size)
    rangeCandidates.push([from, to])
  }
  let seenRange = new Set()
  for (let [from, to] of rangeCandidates) {
    let key = from + ":" + to
    if (seenRange.has(key)) continue
    seenRange.add(key)
    if (from < 0 || to < from || to > orig.content.size) continue
    let cutFrom = from + delta < 0 ? from : from
    let rFrom = Math.min(from, result.content.size)
    let rTo = Math.min(to + delta, result.content.size)
    if (rTo < rFrom) rTo = rFrom
    let cut
    try { cut = result.slice(rFrom, rTo) } catch (e) { continue }
    let maxOpen = Math.min(orig.resolve(from).depth, orig.resolve(to).depth)
    for (let os = 0; os <= Math.min(maxOpen, cut.openStart + 1); os++) {
      for (let oe = 0; oe <= Math.min(maxOpen, cut.openEnd + 1); oe++) {
        let hit = tryOne(from, to, cut.content, os, oe)
        if (hit) return hit
      }
    }
  }
  return new Failure("could not derive a replay for the planned document")
}

// --- finalization: map, inserted, repairs with positions ------------

function finalize(candidate, orig, from, to, slice, schema) {
  let root = candidate.forest
  let size = slice.content.size

  // Absolute position of every PN, keyed by stable id so PNs referenced
  // by the repair list (from cloned forests) resolve to their position
  // in the final tree. Joined shells occupy no tokens themselves.
  let positions = new Map()
  let assign = (forest, pos) => {
    let cur = pos
    for (let pn of forest) {
      positions.set(pn.id, cur)
      if (pn.joined) { cur = assign(pn.children, cur); continue }
      if (pn.isText) cur += pn.nodeSize
      else if (pn.isLeaf) cur += 1
      else cur = assign(pn.children, cur + 1) + 1
    }
    return cur
  }
  assign(root.children, 0)

  let map = buildBoundaryMap(root, size, candidate.joinStarts)

  // inserted region: the result-document span covered by the slice-derived
  // middle forest, including all fills, wrappers and (flattened) joins.
  let insFrom = Infinity, insTo = -1
  for (let pn of walk(candidate.middle)) {
    if (!positions.has(pn.id)) continue
    let start = positions.get(pn.id)
    let end = start + pn.nodeSize
    if (start < insFrom) insFrom = start
    if (end > insTo) insTo = end
  }
  if (!isFinite(insFrom)) { insFrom = 0; insTo = 0 }
  let inserted = {from: insFrom, to: insTo}

  // Repair positions. A join records the type of the shell that merged
  // into its host; its `at` is the seam position.
  let repairs = []
  for (let r of candidate.repairs) {
    let at = positions.has(r.pn.id) ? positions.get(r.pn.id) : 0
    repairs.push({kind: r.kind, at, type: r.pn.type ? r.pn.type.name : null})
  }
  repairs.sort((a, b) => a.at - b.at || KIND_RANK[a.kind] - KIND_RANK[b.kind])

  // Build and verify the replay through the existing Node.replace.
  let replay = buildReplay(orig, candidate, positions)
  if (replay instanceof Failure) return replay
  let replayed
  try { replayed = orig.replace(replay.from, replay.to, replay.slice) }
  catch (e) { return new Failure("replay rejected: " + e.message) }
  if (!replayed.eq(candidate.doc))
    return new Failure("replay does not reproduce planned document")

  return {
    status: "ready",
    doc: candidate.doc,
    inserted,
    map,
    repairs,
    replacement: {from: replay.from, to: replay.to, slice: replay.slice}
  }
}

// Build the slice.content boundary -> result document position map.
// For each source boundary we collect every result position tied to it
// (original token edges, generated-content anchor edges, join seams);
// the minimum is the backward-cursor position (`left`) and the maximum
// the forward-cursor position (`right`).
function buildBoundaryMap(root, size, joinStarts) {
  let points = new Array(size + 1).fill(null).map(() => [])
  let emit = (k, pos) => { if (k >= 0 && k <= size) points[k].push(pos) }

  let walk = (forest, pos) => {
    let cur = pos
    for (let pn of forest) {
      let start = cur
      if (pn.joined && pn.src) {
        // Shell tokens vanish at two seams. Its start token maps to
        // where its children begin; its end token maps to where they
        // finish (the host's matching close boundary).
        let [a, b] = pn.src
        emit(a, start)
        let after = walk(pn.children, start)
        emit(b, after)
        cur = after
        continue
      }
      if (pn.src) {
        let [a, b] = pn.src
        if (pn.isText) {
          let len = pn.text ? pn.text.length : 0
          for (let i = 0; i <= len; i++) emit(a + i, start + i)
        } else if (pn.isLeaf) {
          emit(a, start); emit(b, start + 1)
        } else {
          emit(a, start)
          cur = walk(pn.children, start + 1)
          // End token sits at `cur`; the boundary past the node is
          // start + nodeSize.
          emit(b - 1, cur)
          emit(b, start + pn.nodeSize)
          cur = start + pn.nodeSize
          continue
        }
      } else if (pn.kind == FILL || pn.kind == WRAP) {
        // Generated content attaches to an original boundary, which
        // spans the whole generated subtree.
        if (pn.anchor != null) {
          emit(pn.anchor, start)
          emit(pn.anchor, start + pn.nodeSize)
        }
        if (!pn.isLeaf && !pn.isText) cur = walk(pn.children, start + 1)
      } else if (!pn.isLeaf && !pn.isText) {
        cur = walk(pn.children, start + 1)
      }
      cur = start + pn.nodeSize
    }
    return cur
  }
  walk(root.children, 0)

  let map = []
  for (let k = 0; k <= size; k++) {
    let list = points[k]
    if (!list.length) { map.push({left: 0, right: 0}); continue }
    map.push({left: Math.min(...list), right: Math.max(...list)})
  }
  return map
}

// First/last result positions where the tree differs from the original.
// Comparison stops (treating the whole node as the boundary) whenever
// child counts or types diverge, so it never walks off a missing child.
function firstChangedPos(orig, root) {
  let diff = (aFrag, bList, pos) => {
    if (aFrag.childCount != bList.length) return pos
    let cur = pos
    for (let i = 0; i < aFrag.childCount; i++) {
      let a = aFrag.child(i), b = bList[i]
      if (a.type != b.type || a.isLeaf || b.isLeaf) {
        if (!a.eq(b.toNode(a.type.schema))) return cur
      } else if (!a.eq(b.toNode(a.type.schema))) {
        let inner = diff(a.content, b.children, cur + 1)
        if (inner != null) return inner
      }
      cur += a.nodeSize
    }
    return null
  }
  let r = diff(orig.content, root.children, 0)
  return r == null ? 0 : r
}
function lastChangedPos(orig, root) {
  let diff = (aFrag, bList, posB) => {
    if (aFrag.childCount != bList.length) return posB
    let pb = posB
    for (let ia = aFrag.childCount - 1, ib = bList.length - 1; ia >= 0; ia--, ib--) {
      let a = aFrag.child(ia), b = bList[ib]
      let sizeB = b.nodeSize
      let startB = pb - sizeB
      if (a.type != b.type || a.isLeaf || b.isLeaf) {
        if (!a.eq(b.toNode(a.type.schema))) return pb
      } else if (!a.eq(b.toNode(a.type.schema))) {
        let inner = diff(a.content, b.children, pb - 1)
        if (inner != null) return inner
      }
      pb = startB
    }
    return null
  }
  let total = 0
  for (let pn of root.children) total += pn.nodeSize
  let r = diff(orig.content, root.children, total)
  return r == null ? total : r
}
