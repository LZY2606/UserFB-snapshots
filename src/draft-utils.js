// Shared, side-effect-free helpers for fork drafts.

export function clone(value) {
  return JSON.parse(JSON.stringify(value))
}

export function childrenOf(node) {
  return node && node.children ? node.children : []
}

export function sortedIds(ids) {
  return [...ids].sort((a, b) => (a < b ? -1 : a > b ? 1 : 0))
}

// Clone the node tree only (custom links are irrelevant to structure).
export function plainTree(node) {
  let out = {}
  for (let key of Object.keys(node)) {
    if (key === 'parent' || key === 'children') continue
    let value = node[key]
    // drop any stale parentId marker from an earlier snapshot
    if (key === 'parentId') continue
    out[key] = value && typeof value === 'object' ? JSON.parse(JSON.stringify(value)) : value
  }
  if (node.root === true) out.root = true
  out.children = node.children && node.children.length ? node.children.map(c => plainTree(c)) : []
  return out
}

// Clone the live map into { root, nodes, order } with parentId pointers.
export function snapshotOf(editor) {
  let data = plainTree(editor.nodeData)
  let nodes = new Map()
  let order = []
  let walk = (node, parentId) => {
    node.parentId = parentId
    if (!node.children) node.children = []
    nodes.set(node.id, node)
    order.push(node.id)
    for (let child of node.children) walk(child, node.id)
  }
  walk(data, null)
  return { root: data, nodes, order }
}

// Real objects and parent ids from a live instance (identity preserved).
export function liveObjects(editor) {
  let objects = new Map()
  let parentIds = new Map()
  let order = []
  let walk = (node, parentId) => {
    objects.set(node.id, node)
    parentIds.set(node.id, parentId)
    order.push(node.id)
    let kids = childrenOf(node)
    for (let child of kids) walk(child, node.id)
  }
  walk(editor.nodeData, null)
  return { objects, parentIds, order }
}

export function childIds(snap, parentId) {
  let parent = snap.nodes.get(parentId)
  return parent ? childrenOf(parent).map(c => c.id) : []
}

// Parent plus nearest common-start neighbors. Siblings introduced after the
// fork on either side are ignored, so an inserted sibling is not mistaken for
// a reorder. `baseIds` are the ids that existed at fork time.
export function gapOf(snap, id, baseIds) {
  let node = snap.nodes.get(id)
  if (!node || node.parentId === null) return null
  let siblings = childIds(snap, node.parentId)
  let index = siblings.indexOf(id)
  let left = null
  let right = null
  for (let i = index - 1; i >= 0; i--) {
    if (baseIds.has(siblings[i])) {
      left = siblings[i]
      break
    }
  }
  for (let i = index + 1; i < siblings.length; i++) {
    if (baseIds.has(siblings[i])) {
      right = siblings[i]
      break
    }
  }
  return { parent: node.parentId, left, right }
}

export function gapsEqual(a, b) {
  return (
    !!a &&
    !!b &&
    a.parent === b.parent &&
    a.left === b.left &&
    a.right === b.right
  )
}

export function makeConflict(kind, nodeIds, detail) {
  let ids = sortedIds(new Set(nodeIds))
  return {
    id: `${kind}:${ids.join(',')}`,
    kind,
    nodeIds: ids,
    detail: detail || null,
  }
}

// Compare one snapshot to the fork base. `baseIds` are fork-time ids.
export function changesBetween(base, other, baseIds) {
  let topic = new Map()
  let place = new Map()
  let created = []
  let deleted = []
  for (let id of other.order) {
    let node = other.nodes.get(id)
    let origin = base.nodes.get(id)
    if (!origin) {
      created.push(id)
      continue
    }
    if (node.topic !== origin.topic) {
      topic.set(id, { from: origin.topic, to: node.topic })
    }
    let g = gapOf(other, id, baseIds)
    let bg = gapOf(base, id, baseIds)
    if (!g && !bg) continue // root has no placement
    if (!gapsEqual(g, bg)) {
      place.set(id, { from: bg, to: g })
    }
  }
  for (let id of base.order) {
    if (!other.nodes.has(id)) deleted.push(id)
  }
  return { topic, place, created, deleted }
}

// Cycles among allowed parent edges. `allowed` maps a node to every parent it
// may keep under a mixed resolution; a cycle picks one edge per node, so it is
// a genuine structure conflict even when each single edit was legal.
export function allowedCycles(allowed) {
  let groups = []
  let seen = new Set()
  let path = []
  let onPath = new Map()
  let visited = new Set()
  let dfs = node => {
    visited.add(node)
    onPath.set(node, path.length)
    path.push(node)
    for (let parent of allowed.get(node) || []) {
      if (parent === null || parent === undefined || !allowed.has(parent)) continue
      if (onPath.has(parent)) {
        let cyc = path.slice(onPath.get(parent))
        let key = sortedIds(cyc).join(',')
        if (!seen.has(key)) {
          seen.add(key)
          groups.push(sortedIds(cyc))
        }
      } else if (!visited.has(parent)) {
        dfs(parent)
      }
    }
    path.pop()
    onPath.delete(node)
  }
  for (let node of allowed.keys()) if (!visited.has(node)) dfs(node)
  return groups
}

export function kindRank(kind) {
  return { topic: 0, placement: 1, delete: 2, cycle: 3 }[kind] || 0
}

// Merge conflict groups that share any node id, keeping the strongest kind and
// the union of node ids. Interdependent structure must be decided as one group.
export function mergeConflictGroups(groups) {
  let merged = []
  let consumed = new Set()
  for (let i = 0; i < groups.length; i++) {
    if (consumed.has(i)) continue
    let group = {
      kind: groups[i].kind,
      nodeIds: [...groups[i].nodeIds],
      detail: groups[i].detail,
    }
    let changed = true
    while (changed) {
      changed = false
      for (let j = 0; j < groups.length; j++) {
        if (i === j || consumed.has(j)) continue
        if (groups[j].nodeIds.some(id => group.nodeIds.includes(id))) {
          consumed.add(j)
          group.nodeIds = [...new Set([...group.nodeIds, ...groups[j].nodeIds])]
          if (kindRank(groups[j].kind) > kindRank(group.kind)) {
            group.kind = groups[j].kind
            group.detail = groups[j].detail
          }
          changed = true
        }
      }
    }
    group.nodeIds = sortedIds(group.nodeIds)
    group.id = `${group.kind}:${group.nodeIds.join(',')}`
    merged.push(group)
  }
  return merged
}
