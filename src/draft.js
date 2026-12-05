// Fork drafts: an independent map merged back into the live map in-process.
// Drafts never share model objects, parent pointers or DOM with the origin.
// All production lookups stay scoped to their own container.

import {
  clone,
  plainTree,
  allowedCycles,
  sortedIds,
  snapshotOf,
  liveObjects,
  childIds,
  gapsEqual,
  makeConflict,
  changesBetween,
  mergeConflictGroups,
  childrenOf,
} from './draft-utils'
import { createExpander, createTopic } from './utils/dom'

let $d = document

function silentInit(instance) {
  let log = console.log
  console.log = () => {}
  try {
    instance.init()
  } finally {
    console.log = log
  }
}

function stripNodeFields(node) {
  let fields = {}
  for (let key of Object.keys(node)) {
    if (['id', 'parentId', 'parent', 'children', 'topic'].includes(key)) continue
    fields[key] = clone(node[key])
  }
  return fields
}

// ---------------------------------------------------------------------------
// Selection, dependency closure and conflict analysis (side-effect free).
// ---------------------------------------------------------------------------

function analyse(draftSnap, mainSnap, baseSnap, baseIds) {
  return {
    baseChanges: changesBetween(baseSnap, draftSnap, baseIds),
    mainChanges: changesBetween(baseSnap, mainSnap, baseIds),
  }
}

function selectClosure(roots, draftSnap, baseSnap, baseIds, draftCreatedIds) {
  let selected = new Set()
  let deletedSelected = new Set()
  let walk = id => {
    if (selected.has(id)) return
    let node = draftSnap.nodes.get(id)
    if (!node) return
    selected.add(id)
    for (let child of childrenOf(node)) walk(child.id)
  }
  for (let id of roots) walk(id)
  // Base descendants of selected nodes that no longer exist in the draft.
  for (let id of baseSnap.order) {
    let node = baseSnap.nodes.get(id)
    if (!node || node.parentId === null) continue
    if (draftSnap.nodes.has(id)) continue
    let cursor = node.parentId
    let underSelected = false
    while (cursor !== null) {
      if (selected.has(cursor)) {
        underSelected = true
        break
      }
      let p = baseSnap.nodes.get(cursor)
      cursor = p ? p.parentId : null
    }
    if (underSelected) deletedSelected.add(id)
  }
  // A root that only exists at fork time, or was created in the draft and later
  // deleted there, still expresses a deletion.
  for (let id of roots) {
    if (draftSnap.nodes.has(id)) continue
    let node = baseSnap.nodes.get(id)
    if (node) {
      deletedSelected.add(id)
      let cursor = node.parentId
      while (cursor !== null) {
        selected.add(cursor)
        let p = baseSnap.nodes.get(cursor)
        cursor = p ? p.parentId : null
      }
    } else if (draftCreatedIds && draftCreatedIds.has(id)) {
      deletedSelected.add(id)
    }
  }
  return { selected, deletedSelected }
}

function dependencyClosure(selected, draftSnap, baseIds) {
  let deps = new Set()
  for (let id of selected) {
    let node = draftSnap.nodes.get(id)
    if (!node) continue
    let cursor = node
    while (cursor.parentId !== null && cursor.parentId !== undefined) {
      let parentId = cursor.parentId
      if (baseIds.has(parentId)) break
      deps.add(parentId)
      cursor = draftSnap.nodes.get(parentId)
      if (!cursor) break
    }
  }
  return deps
}

function buildConflicts({draftSnap, mainSnap, baseSnap, baseIds, selected, deletedSelected, deps, baseChanges, mainChanges, carry}) {
  let groups = []
  let topicConflictIds = new Set()
  let placementConflictIds = new Set()
  let deleteRoots = new Set()

  // title conflicts on existing selected nodes
  for (let [id, bc] of baseChanges.topic) {
    if (!carry.has(id)) continue
    let mc = mainChanges.topic.get(id)
    if (mc && mc.to !== bc.to) {
      topicConflictIds.add(id)
      groups.push(makeConflict('topic', [id], {main: mc.to, draft: bc.to, base: bc.from}))
    }
  }

  // placement conflicts on existing selected nodes
  for (let [id, bc] of baseChanges.place) {
    if (!carry.has(id)) continue
    let mc = mainChanges.place.get(id)
    if (mc && !gapsEqual(bc.to, mc.to)) {
      placementConflictIds.add(id)
      groups.push(makeConflict('placement', [id], {main: mc.to, draft: bc.to, base: bc.from}))
    }
  }

  // draft deletion meets main-side new descendants
  for (let id of deletedSelected) {
    let live = mainSnap.nodes.get(id)
    if (!live) continue
    let gained = []
    let stack = childIds(mainSnap, id)
    while (stack.length) {
      let next = []
      for (let cid of stack) {
        if (!baseSnap.nodes.has(cid)) gained.push(cid)
        next.push(...childIds(mainSnap, cid))
      }
      stack = next
    }
    if (gained.length) {
      deleteRoots.add(id)
      groups.push(makeConflict('delete', [id, ...gained], {main: 'kept', draft: 'deleted', rootId: id}))
    }
  }

  // Candidate merged structure: for every node, the parents it could keep under
  // a mixed main/draft resolution. A cycle across the two maps is one
  // structural conflict even though each single operation is legal.
  let allowed = new Map()
  for (let id of mainSnap.order) {
    let parent = mainSnap.nodes.get(id).parentId
    allowed.set(id, parent === null ? [] : [parent])
  }
  let removedForCandidate = new Set(deletedSelected)
  for (let id of deletedSelected) {
    // the whole subtree would go
    let stack = childIds(mainSnap, id)
    while (stack.length) {
      let next = []
      for (let cid of stack) {
        removedForCandidate.add(cid)
        next.push(...childIds(mainSnap, cid))
      }
      stack = next
    }
  }
  if (deleteRoots.size) {
    for (let id of deleteRoots) removedForCandidate.delete(id)
  }
  for (let id of removedForCandidate) allowed.delete(id)
  // Every draft placement is a possible edge too, not only selected nodes, so
  // cross-parent moves on both sides are checked together.
  for (let [id, change] of baseChanges.place) {
    if (!allowed.has(id)) continue
    let list = allowed.get(id)
    if (change.to.parent !== null && !list.includes(change.to.parent)) list.push(change.to.parent)
  }
  for (let id of draftSnap.order) {
    if (baseIds.has(id)) continue
    let node = draftSnap.nodes.get(id)
    allowed.set(id, node.parentId === null ? [] : [node.parentId])
  }
  let cycles = allowedCycles(allowed)
  for (let cyc of cycles) {
    groups.push(makeConflict('cycle', cyc, {candidate: 'cycle'}))
  }

  groups = mergeConflictGroups(groups)
  let conflicts = groups.map(g => ({
    id: g.id,
    kind: g.kind,
    nodeIds: g.nodeIds,
    detail: clone(g.detail),
  }))
  return {
    groups,
    conflicts,
    carry,
    topicConflictIds,
    placementConflictIds,
    deleteRoots,
  }
}

// ---------------------------------------------------------------------------
// Plan construction.
// ---------------------------------------------------------------------------

function buildPlan({roots, draftSnap, mainSnap, baseSnap, baseIds, draftCreatedIds}) {
  let {baseChanges, mainChanges} = analyse(draftSnap, mainSnap, baseSnap, baseIds)
  let {selected, deletedSelected} = selectClosure(roots, draftSnap, baseSnap, baseIds, draftCreatedIds)
  let deps = dependencyClosure(selected, draftSnap, baseIds)
  let carry = new Set([...selected, ...deps])
  let conflictInfo = buildConflicts({
    draftSnap, mainSnap, baseSnap, baseIds, carry,
    selected, deletedSelected, deps, baseChanges, mainChanges,
  })

  let unitIds = new Set()
  for (let id of selected) if (draftSnap.nodes.has(id)) unitIds.add(id)
  for (let id of deps) unitIds.add(id)

  let units = []
  for (let id of draftSnap.order) {
    if (!unitIds.has(id)) continue
    let node = draftSnap.nodes.get(id)
    let isNew = !baseIds.has(id) && !mainSnap.nodes.has(id)
    units.push({
      id,
      isNew,
      parentId: node.parentId,
      topic: node.topic,
      draftOrder: childIds(draftSnap, node.parentId),
      fields: isNew ? stripNodeFields(node) : null,
      expanded: node.expanded,
    })
  }

  // Topic values merged from the draft when main did not diverge.
  let topicApplies = []
  for (let [id, bc] of baseChanges.topic) {
    if (!conflictInfo.carry.has(id)) continue
    if (conflictInfo.topicConflictIds.has(id)) continue
    topicApplies.push({id, topic: bc.to})
  }

  // Placement values merged from the draft when main did not diverge.
  let placementApplies = []
  for (let [id, bc] of baseChanges.place) {
    if (!conflictInfo.carry.has(id)) continue
    if (conflictInfo.placementConflictIds.has(id)) continue
    placementApplies.push({id, parentId: bc.to.parent})
  }

  let deletes = []
  for (let id of deletedSelected) {
    if (conflictInfo.deleteRoots.has(id)) continue
    deletes.push({id})
  }

  return {
    roots: clone(roots),
    baseIds,
    selected: sortedIds(selected),
    deletedSelected: sortedIds(deletedSelected),
    deps: sortedIds(deps),
    deletes,
    units,
    topicApplies,
    placementApplies,
    groups: conflictInfo.groups,
    conflicts: conflictInfo.conflicts,
    topicConflictIds: conflictInfo.topicConflictIds,
    placementConflictIds: conflictInfo.placementConflictIds,
    deleteRoots: conflictInfo.deleteRoots,
    addedDependencies: sortedIds(deps),
    baseChanges,
    mainChanges,
    carry,
    draftSnap,
    mainSnap,
    baseSnap,
  }
}

// ---------------------------------------------------------------------------
// Apply-time resolution.
// ---------------------------------------------------------------------------

function decideNodes(plan, choices) {
  // Node-level decision from the groups the node belongs to. A merged group
  // shares one choice; `draft` means adopt every draft field of the node.
  let decision = new Map()
  for (let group of plan.groups) {
    let choice = choices[group.id]
    for (let id of group.nodeIds) {
      let prev = decision.get(id)
      // Groups sharing a node are merged upstream; a draft decision wins, else
      // the node follows main only if every one of its groups keeps main.
      if (prev === undefined) decision.set(id, choice)
      else if (choice === 'draft') decision.set(id, 'draft')
    }
  }
  return decision
}

function computeTarget(plan, choices, live) {
  let nodeDecision = decideNodes(plan, choices)
  let deletedRoots = new Set()
  let keptRoots = new Set()
  for (let group of plan.groups) {
    if (group.kind === 'delete' || group.rootId) {
      let rootId = group.detail && group.detail.rootId
      if (!rootId) continue
      if (choices[group.id] === 'draft') deletedRoots.add(rootId)
      else keptRoots.add(rootId)
    }
  }
  for (let d of plan.deletes) deletedRoots.add(d.id)

  let baseIds = plan.baseIds
  let draftSnap = plan.draftSnap
  let baseChanges = plan.baseChanges

  // Delete cascade over the live tree.
  let removed = new Set()
  let liveKids = id => {
    let obj = live.objects.get(id)
    if (!obj || !obj.children) return []
    return obj.children.map(c => (c && c.id !== undefined ? c.id : c))
  }
  let cascade = id => {
    if (removed.has(id)) return
    removed.add(id)
    for (let child of liveKids(id)) cascade(child)
  }
  for (let id of deletedRoots) cascade(id)
  // A delete conflict decided `main` keeps the node and every descendant.
  for (let id of keptRoots) {
    removed.delete(id)
    for (let rid of subtreeIds(live, id)) removed.delete(rid)
  }

  let newUnits = plan.units.filter(u => u.isNew && !removed.has(u.id))
  // Existing nodes reuse the live model objects; only fork-created nodes are new.
  let objects = new Map(live.objects)
  // New objects adopt draft content; existing keep main identity.
  for (let unit of newUnits) {
    if (objects.has(unit.id)) continue
    let obj = clone(unit.fields || {})
    obj.id = unit.id
    obj.topic = unit.topic
    if (unit.expanded !== undefined) obj.expanded = unit.expanded
    objects.set(unit.id, obj)
  }

  // Parent assignment.
  let parentOf = new Map()
  for (let [id, parentId] of live.parentIds) {
    if (!removed.has(id)) parentOf.set(id, parentId)
  }

  let repositioned = new Set()
  for (let unit of newUnits) {
    parentOf.set(unit.id, unit.parentId)
    repositioned.add(unit.id)
  }
  for (let id of live.order) {
    if (removed.has(id)) continue
    let nodeChoice = nodeDecisionFor(nodeDecision, id)
    let inDraft = draftSnap.nodes.has(id)
    if (nodeChoice === 'draft' && inDraft) {
      let target = draftSnap.nodes.get(id).parentId
      if (target !== null && !removed.has(target)) {
        parentOf.set(id, target)
        repositioned.add(id)
      } else if (target === null) {
        parentOf.set(id, null)
      }
    } else if (nodeChoice !== 'main' && plan.carry.has(id) && baseChanges.place.has(id) && inDraft) {
      let target = baseChanges.place.get(id).to.parent
      if (target !== null && !removed.has(target)) {
        parentOf.set(id, target)
        repositioned.add(id)
      }
    }
  }
  // Nodes whose group was decided `main` keep their main title and structure;
  // they are never re-parented or re-gapped by this merge.
  let mainKept = new Set()
  for (let group of plan.groups) {
    if (choices[group.id] === 'main') group.nodeIds.forEach(id => mainKept.add(id))
  }
  // Fork-created nodes always exist and are never part of a main decision.
  for (let id of plan.baseIds) {
    if (!live.objects.has(id) && !draftSnap.nodes.has(id)) mainKept.add(id)
  }
  // Apply unit parent targets first (fork-created nodes and draft-side moves).
  // Re-parent an existing node only when the draft actually moved it; a main
  // choice on a conflicted node keeps the main parent.
  for (let unit of plan.units) {
    if (removed.has(unit.id)) continue
    if (mainKept.has(unit.id)) continue
    let choice = nodeDecision.get(unit.id)
    if (choice === 'main') continue
    if (unit.parentId === null) continue
    let isNew = unit.isNew
    let moved = plan.baseChanges.place.has(unit.id)
    if (!isNew && !moved) {
      if (!parentOf.has(unit.id)) parentOf.set(unit.id, unit.parentId)
      continue
    }
    if (moved && nodeDecision.has(unit.id) && choice !== 'draft') continue
    if (unit.isNew && choice === 'draft') {
      parentOf.set(unit.id, unit.parentId)
      continue
    }
    if (!parentOf.has(unit.id)) parentOf.set(unit.id, unit.parentId)
  }
  // Only fork-created nodes and nodes whose draft placement changed relative to
  // the fork point take a draft gap. Unchanged positions keep the main value.
  for (let unit of plan.units) {
    if (removed.has(unit.id)) continue
    if (mainKept.has(unit.id)) continue
    let isNew = unit.isNew
    let moved = plan.baseChanges.place.has(unit.id)
    if (!isNew && !moved) continue
    let choice = nodeDecision.get(unit.id)
    if (moved && choice === 'main') continue
    if (!parentOf.has(unit.id)) parentOf.set(unit.id, unit.parentId)
    repositioned.add(unit.id)
  }

  // Validate unique parent (by construction), live parents and acyclicity.
  let problem = false
  for (let [id, parentId] of parentOf) {
    if (parentId === null || parentId === undefined) continue
    if (!objects.has(parentId) || removed.has(parentId)) {
      problem = true
      break
    }
  }
  // A cycle can only survive if the resolved target edges form one.
  let decidedEdges = new Map()
  for (let [id, parentId] of parentOf) decidedEdges.set(id, parentId === null ? [] : [parentId])
  let cycles = allowedCycles(decidedEdges)

  if (cycles.length) problem = true
  if (problem) return {blocked: true}

  // Sibling order: keep main-only siblings in place, re-gap units by draft
  // order against common-start siblings.
  let draftOrderCache = new Map()
  let draftChildren = parentId => {
    if (draftOrderCache.has(parentId)) return draftOrderCache.get(parentId)
    let node = draftSnap.nodes.get(parentId)
    let ids = node ? childrenOf(node).map(c => c.id) : []
    draftOrderCache.set(parentId, ids)
    return ids
  }

  let rootId = live.order[0]

  let orderByParent = new Map()
  let finalOrderFor = parentId => {
    if (orderByParent.has(parentId)) return orderByParent.get(parentId)
    let parentObj = objects.get(parentId)
    let liveOrder = []
    if (parentObj && parentObj.children) {
      for (let child of parentObj.children) {
        let cid = child && child.id !== undefined ? child.id : child
        liveOrder.push(cid)
      }
    }
    if (!liveOrder.length) liveOrder = childIds(plan.mainSnap, parentId)
    let baseOrder = liveOrder.filter(
      id =>
        !removed.has(id) &&
        objects.has(id) &&
        parentOf.get(id) === parentId &&
        !repositioned.has(id)
    )
    // append any surviving child that main order missed
    for (let id of parentOf.keys()) {
      if (
        parentOf.get(id) === parentId &&
        !removed.has(id) &&
        !repositioned.has(id) &&
        !baseOrder.includes(id)
      ) {
        baseOrder.push(id)
      }
    }
    let order = [...baseOrder]
    let draftSibs = draftChildren(parentId)
    let placed = new Set(order)
    let placing = new Set()
    let place = id => {
      if (placed.has(id)) return
      if (placing.has(id)) return
      placing.add(id)
      let index = draftSibs.indexOf(id)
      let right = null
      for (let i = index + 1; i < draftSibs.length; i++) {
        let cand = draftSibs[i]
        if (!objects.has(cand) || removed.has(cand)) continue
        if (parentOf.get(cand) !== parentId) continue
        if (!plan.baseIds.has(cand)) continue
        right = cand
        break
      }
      if (right) {
        if (!placed.has(right)) {
          // A right common-start sibling must be laid down first.
          place(right)
        }
        if (placed.has(right)) {
          order.splice(order.indexOf(right), 0, id)
        } else {
          order.push(id)
        }
      } else {
        let left = null
        for (let i = index - 1; i >= 0; i--) {
          let cand = draftSibs[i]
          if (!objects.has(cand) || removed.has(cand)) continue
          if (parentOf.get(cand) !== parentId) continue
          if (!plan.baseIds.has(cand)) continue
          left = cand
          break
        }
        if (left) {
          if (!placed.has(left)) place(left)
          if (placed.has(left)) order.splice(order.indexOf(left) + 1, 0, id)
          else order.push(id)
        } else {
          order.push(id)
        }
      }
      placed.add(id)
      placing.delete(id)
    }
    let unitHere = draftSibs.filter(
      id =>
        repositioned.has(id) &&
        !removed.has(id) &&
        objects.has(id) &&
        parentOf.get(id) === parentId
    )
    for (let id of unitHere) place(id)
    // safety: any surviving child assigned here but not laid down
    for (let id of parentOf.keys()) {
      if (parentOf.get(id) === parentId && !removed.has(id) && objects.has(id) && !placed.has(id)) {
        order.push(id)
        placed.add(id)
      }
    }
    orderByParent.set(parentId, order)
    return order
  }

  // Materialise children arrays for every object.
  let allParentObjects = [...objects.keys()]
  for (let id of allParentObjects) {
    let hasChildren = [...parentOf.values()].some(p => p === id)
    let root = id === rootId
    if (root || hasChildren) {
      let order = finalOrderFor(id)
      let kids = order.map(cid => objects.get(cid)).filter(Boolean)
      if (root || kids.length) {
        objects.get(id).children = kids
        if (!root && kids.length) {
          if (objects.get(id).expanded === false) {
            // keep the fold; children stay in the model but hidden
          } else if (objects.get(id).expanded === undefined) {
            objects.get(id).expanded = true
          }
        }
      }
      if (!root && kids.length === 0) delete objects.get(id).children
    } else if (!root) {
      // no children
      if (objects.get(id).children) delete objects.get(id).children
    }
  }
  // root always carries children array even if empty
  objects.get(rootId).children = (orderByParent.get(rootId) || [])
    .map(cid => objects.get(cid))
    .filter(Boolean)

  // Every node must appear under exactly one parent's children array.
  let placements = 0
  for (let [id, obj] of objects) {
    for (let child of childrenOf(obj)) {
      placements += 1
      if (!objects.has(child.id)) return {blocked: true}
    }
  }
  let expectedPlacements = 0
  for (let [id, parentId] of parentOf) {
    if (parentId !== null && parentId !== undefined) expectedPlacements += 1
  }
  if (placements !== expectedPlacements) return {blocked: true}

  // Parent pointers
  let rebuild = (node, parent) => {
    node.parent = parent
    for (let child of childrenOf(node)) rebuild(child, node)
  }
  rebuild(objects.get(rootId), undefined)

  // Fold state: visible originals keep their main fold; new nodes use draft.
  let foldKeep = new Set()
  for (let [id, obj] of live.objects) {
    if (removed.has(id)) continue
    if (!objects.has(id)) continue
    if (obj.expanded === false) foldKeep.add(id)
  }

  // Changed set
  let changed = []
  for (let unit of newUnits) changed.push(unit.id)
  for (let id of removed) if (!newUnits.some(u => u.id === id)) changed.push(id)
  for (let id of live.order) {
    if (removed.has(id)) continue
    if (parentOf.get(id) !== live.parentIds.get(id)) {
      if (!changed.includes(id)) changed.push(id)
    }
  }
  for (let app of plan.topicApplies) {
    let obj = objects.get(app.id)
    if (!obj) continue
    obj.topic = app.topic
    if (!changed.includes(app.id)) changed.push(app.id)
  }
  // Topic decisions for conflicted nodes.
  for (let id of plan.topicConflictIds) {
    let obj = objects.get(id)
    if (!obj) continue
    let decision = nodeDecisionFor(nodeDecision, id)
    if (decision === 'draft') {
      obj.topic = plan.baseChanges.topic.get(id).to
      if (!changed.includes(id)) changed.push(id)
    }
  }
  // Units' topic for new nodes already set; existing units keep main topic
  // unless merged above. Ensure new nodes always carry draft fields.
  for (let unit of newUnits) {
    let obj = objects.get(unit.id)
    if (obj.topic !== unit.topic) obj.topic = unit.topic
    if (unit.fields) for (let key of Object.keys(unit.fields)) obj[key] = clone(unit.fields[key])
    if (unit.expanded !== undefined) obj.expanded = unit.expanded
  }

  return {
    blocked: false,
    rootId,
    objects,
    removed,
    parentOf,
    orderByParent,
    changed: sortedIds(new Set(changed)),
    nodeDecision,
    newUnits,
    foldKeep,
  }
}

function nodeDecisionFor(decisionMap, id) {
  return decisionMap.has(id) ? decisionMap.get(id) : null
}

function subtreeIds(live, id) {
  let out = [id]
  let kidsOf = pid => {
    let obj = live.objects.get(pid)
    if (!obj || !obj.children) return []
    return obj.children.map(c => (c && c.id !== undefined ? c.id : c))
  }
  let stack = kidsOf(id)
  while (stack.length) {
    let next = []
    for (let cid of stack) {
      out.push(cid)
      next.push(...kidsOf(cid))
    }
    stack = next
  }
  return out
}

// ---------------------------------------------------------------------------
// DOM reconciliation: incremental, preserves existing tpc element identity.
// Never calls init()/layout().
// ---------------------------------------------------------------------------

function reconcileFold(editor, resolved) {
  // Re-apply a collapsed triangle for main-side visible nodes whose model
  // children changed. New nodes' fold was established by reconcileDom.
  for (let id of resolved.foldKeep) {
    let tpc = editor.findNode(id)
    if (!tpc) continue
    let obj = resolved.objects.get(id)
    if (!obj || obj.expanded !== false) continue
    let top = tpc.parentElement
    if (!top) continue
    let epd = null
    for (let child of Array.from(top.children)) if (child.localName === 'epd') epd = child
    if (epd) {
      epd.expanded = false
      epd.innerHTML = '+'
      epd.className = ''
    }
  }
  // Clear stale class on any element left selected outside the chosen node.
  let keep = resolved.selectionId ? editor.findNode(resolved.selectionId) : null
  for (let tpc of Array.from(editor.mindElixirBox.querySelectorAll('tpc'))) {
    if (tpc !== keep && tpc.className === 'selected') tpc.className = ''
  }
}

function reconcileDom(editor, resolved) {
  let {rootId, objects, removed, orderByParent, parentOf} = resolved
  let tpcById = new Map()
  let grpById = new Map()
  let rootTpc = null
  let domNodes = Array.from(editor.mindElixirBox.querySelectorAll('tpc'))
  for (let tpc of domNodes) {
    let obj = tpc.nodeObj
    if (!obj || obj.id === undefined) continue
    if (tpc.parentElement && tpc.parentElement.localName === 'root') {
      rootTpc = tpc
      continue
    }
    let id = obj.id
    tpcById.set(id, tpc)
    let grp = tpc.parentElement && tpc.parentElement.parentElement
    if (grp && (grp.localName === 'grp' || grp.tagName === 'GRP')) grpById.set(id, grp)
  }

  // Remove DOM for deleted nodes. Removing a parent removes its descendant
  // groups too; later removals of detached elements are no-ops.
  for (let id of removed) {
    let grp = grpById.get(id)
    if (grp && grp.parentElement) grp.remove()
  }

  // Create bare DOM for new objects.
  for (let [id, obj] of objects) {
    if (tpcById.has(id)) continue
    let grp = $d.createElement('GRP')
    let top = $d.createElement('t')
    let tpc = createTopic(obj)
    top.appendChild(tpc)
    grp.appendChild(top)
    tpcById.set(id, tpc)
    grpById.set(id, grp)
  }

  // Root topic text (main root topic is retained).
  let rootObj = objects.get(rootId)
  if (rootTpc) rootTpc.innerHTML = rootObj.topic
  if (rootTpc) rootTpc.nodeObj = rootObj

  let orderCache = new Map()
  let childrenFor = id => {
    if (orderCache.has(id)) return orderCache.get(id)
    let arr = orderByParent.get(id)
    if (!arr) {
      let obj = objects.get(id)
      arr = obj && obj.children ? obj.children.map(c => c.id) : []
    }
    orderCache.set(id, arr)
    return arr
  }

  // Traverse final tree parent-first.
  let queue = [rootId]
  let seen = new Set([rootId])
  while (queue.length) {
    let parentId = queue.shift()
    let parentObj = objects.get(parentId)
    if (!parentObj) continue
    let kids = childrenFor(parentId)
    let isRoot = parentId === rootId

    if (isRoot) {
      // root: primary grps live directly in the box
      let box = editor.box
      for (let cid of kids) {
        queue.push(cid)
        let grp = grpById.get(cid)
        if (!grp) continue
        if (!box.contains(grp)) box.appendChild(grp)
        else box.appendChild(grp) // re-append enforces order
        if (!grp.className) editor.processPrimaryNode(grp, objects.get(cid))
      }
      // drop any stray primary grp not in kids (removed ones already removed)
      continue
    }

    let tpc = tpcById.get(parentId)
    let grp = grpById.get(parentId)
    if (!tpc || !grp) continue
    let top = tpc.parentElement
    if (!top) continue

    let hasChildren = kids.length > 0
    let expanded = parentObj.expanded !== false

    // expander
    let epd = null
    for (let child of Array.from(top.children)) {
      if (child.localName === 'epd') epd = child
    }
    if (hasChildren) {
      if (!epd) {
        epd = createExpander(expanded)
        top.appendChild(epd)
      }
      epd.expanded = expanded
      epd.innerHTML = expanded ? '-' : '+'
      epd.className = expanded ? 'minus' : ''
    } else if (epd) {
      epd.remove()
    }

    let container = null
    for (let child of Array.from(grp.children)) {
      if (child.localName === 'children') container = child
    }
    if (hasChildren && expanded) {
      if (!container) {
        container = $d.createElement('children')
        let after = top.nextSibling
        if (after) grp.insertBefore(container, after)
        else grp.appendChild(container)
      }
      for (let cid of kids) {
        queue.push(cid)
        let childGrp = grpById.get(cid)
        if (!childGrp) continue
        // nested nodes carry no primary direction class
        if (childGrp.className === 'rhs' || childGrp.className === 'lhs') {
          childGrp.className = ''
          delete objects.get(cid).direction
        }
        container.appendChild(childGrp)
      }
    } else {
      if (container) container.remove()
      // children remain in the model; when expanded later layout rebuilds them
      for (let cid of kids) queue.push(cid)
    }
  }

  // Clear stale selection on removed elements and preserve/redirect selection.
  editor.currentNode = editor.currentNode || null
  let selectedId = resolved.selectionId
  let selectedTpc = selectedId ? tpcById.get(selectedId) : null
  if (editor.currentNode && editor.currentNode.className === 'selected') {
    // currentNode element may be removed; keep only if still attached
    if (!editor.mindElixirBox.contains(editor.currentNode)) editor.currentNode = null
  }
  if (selectedTpc) {
    selectedTpc.className = 'selected'
    editor.currentNode = selectedTpc
  } else if (selectedId === null) {
    editor.currentNode = null
  }
}

// ---------------------------------------------------------------------------

export function createFork(Ctor, editor, options) {
  options = options || {}
  let baseSnap = snapshotOf(editor)
  let baseIds = new Set(baseSnap.order)
  let draftData = { nodeData: plainTree(editor.nodeData), linkData: {} }
  // Every id the draft has ever created, so a subtree later deleted in the
  // draft can still be named as a preview root and reported as a deletion.
  let draftCreatedIds = new Set()
  let syntheticIds = new Set()

  let domNode = null
  if (options.el) {
    domNode = typeof options.el === 'string' ? document.querySelector(options.el) : options.el
  }
  if (!domNode) {
    const tag = 'draft-' + Math.random().toString(16).slice(2)
    domNode = document.createElement('div')
    domNode.id = tag
    domNode.style.display = 'none'
    document.body.appendChild(domNode)
  }
  let draft = new Ctor({
    el: domNode,
    data: draftData,
    direction: editor.direction,
    locale: editor.locale,
    contextMenu: false,
    toolBar: false,
    nodeMenu: false,
    keypress: false,
    draggable: false,
    allowUndo: false,
  })
  silentInit(draft)
  // Capture ids the draft creates (even if they are deleted again later).
  draft.bus.addListener('operation', operation => {
    const obj = operation && operation.obj
    if (!obj) return
    if (operation.name === 'addChild' || operation.name === 'insertSibling') {
      const created = Array.isArray(obj) ? obj : [obj]
      for (const node of created) {
        if (node && node.id !== undefined && !syntheticIds.has(node.id)) draftCreatedIds.add(node.id)
      }
    }
  })

  let closed = false
  let tokenSeq = 0
  let plans = new Map()

  function fingerprint() {
    // Edits (content, structure, fold) invalidate a plan; mere selection does
    // not, because apply preserves or redirects selection explicitly.
    return `${editor.revision || 0}/${draft.revision || 0}`
  }

  function preview(roots) {
    if (closed) {
      return {status: 'closed', token: null, addedDependencies: [], conflicts: []}
    }
    if (!Array.isArray(roots)) throw new TypeError('roots must be an array of node ids')
    let draftSnap = snapshotOf(draft)
    for (let id of draftSnap.order) {
      if (!baseIds.has(id)) draftCreatedIds.add(id)
    }
    // ids created then deleted by the draft are no longer in the snapshot;
    // detect them from the last known draft tree's own history via operations

    let mainSnap = snapshotOf(editor)
    if (roots.some(id => id === draftSnap.root.id))
      throw new Error('a preview root cannot be the whole map root')
    for (let id of roots) {
      if (!draftSnap.nodes.has(id) && !baseSnap.nodes.has(id) && !draftCreatedIds.has(id))
        throw new Error(`unknown preview root: ${id}`)
    }
    roots = [...new Set(roots)]
    let plan = buildPlan({roots, draftSnap, mainSnap, baseSnap, baseIds, draftCreatedIds})
    plan.token = `draft-${tokenSeq++}-${Date.now()}`
    plan.fingerprint = fingerprint()
    plans.set(plan.token, plan)
    return {
      status: plan.conflicts.length ? 'conflict' : 'ready',
      token: plan.token,
      addedDependencies: plan.addedDependencies,
      conflicts: clone(plan.conflicts),
    }
  }

  function cancel() {
    if (closed) return {status: 'closed'}
    closed = true
    plans.clear()
    return {status: 'cancelled'}
  }

  function apply(token, choices) {
    if (closed) return {status: 'closed', changed: []}
    let plan = plans.get(token)
    if (!plan) return {status: 'stale', changed: []}
    if (fingerprint() !== plan.fingerprint) return {status: 'stale', changed: []}
    let live = liveObjects(editor)
    let draftSnap = snapshotOf(draft)
    if (!sameTree(live, plan.mainSnap) || !sameTree(draftSnap, plan.draftSnap))
      return {status: 'stale', changed: []}

    choices = choices || {}
    for (let key of Object.keys(choices)) {
      if (choices[key] !== 'main' && choices[key] !== 'draft')
        throw new TypeError(`choice for ${key} must be "main" or "draft"`)
    }
    let unresolved = plan.groups.filter(g => choices[g.id] === undefined)
    if (unresolved.length) return {status: 'conflict', changed: []}

    let resolved = computeTarget(plan, choices, live)
    if (resolved.blocked) return {status: 'blocked', changed: []}

    // Selection target before DOM mutation.
    let previousId =
      editor.currentNode && editor.currentNode.nodeObj ? editor.currentNode.nodeObj.id : null
    resolved.previousId = previousId
    let selectionId = null
    if (previousId) {
      if (resolved.objects.has(previousId) && !resolved.removed.has(previousId)) {
        selectionId = previousId
      } else {
        let cursor = live.parentIds.get(previousId)
        while (cursor !== null && cursor !== undefined) {
          if (resolved.objects.has(cursor) && !resolved.removed.has(cursor)) {
            selectionId = cursor
            break
          }
          cursor = live.parentIds.get(cursor)
        }
      }
      if (!selectionId) selectionId = resolved.rootId
    }
    resolved.selectionId = selectionId

    // Link data: keep live links whose endpoints survive; never import drafts.
    for (let key of Object.keys(editor.linkData)) {
      let link = editor.linkData[key]
      let fromId = link.from && link.from.nodeObj ? link.from.nodeObj.id : link.from
      let toId = link.to && link.to.nodeObj ? link.to.nodeObj.id : link.to
      if (resolved.removed.has(fromId) || resolved.removed.has(toId)) {
        delete editor.linkData[key]
        continue
      }
      if (!resolved.objects.has(fromId) || !resolved.objects.has(toId)) {
        delete editor.linkData[key]
      }
    }

    // Fold state of nodes visible before the merge stays with the main map;
    // settle it before reconciling so the DOM is mounted with the right fold.
    for (let id of resolved.foldKeep) {
      let obj = resolved.objects.get(id)
      if (obj && !resolved.removed.has(id)) obj.expanded = false
    }
    // Commit model onto the live root object (identity preserved), then DOM.
    let rootObj = resolved.objects.get(resolved.rootId)
    editor.nodeData = rootObj
    reconcileDom(editor, resolved)
    reconcileFold(editor, resolved)

    // keep links pointing at the surviving tpc elements
    for (let key of Object.keys(editor.linkData)) {
      let link = editor.linkData[key]
      let fromId = link.from && link.from.nodeObj ? link.from.nodeObj.id : link.from
      let toId = link.to && link.to.nodeObj ? link.to.nodeObj.id : link.to
      link.from = editor.findNode(fromId) || link.from
      link.to = editor.findNode(toId) || link.to
    }

    editor.linkDiv()
    editor.bus.fire('operation', {name: 'draftApply'})
    closed = true
    plans.clear()
    return {status: 'applied', changed: resolved.changed}
  }

  return {
    editor: draft,
    preview,
    apply,
    cancel,
    get closed() {
      return closed
    },
  }
}

function sameTree(x, y) {
  // x may be a live map {objects,parentIds,order} or a snapshot {nodes,order}
  if (!y || !y.nodes) return false
  let xObjects = x.objects || x.nodes
  let xParent = x.parentIds || null
  if (x.order.length !== y.order.length) return false
  for (let i = 0; i < x.order.length; i++) {
    let id = x.order[i]
    if (id !== y.order[i]) return false
    let a = xObjects.get(id)
    let b = y.nodes.get(id)
    if (!a || !b) return false
    if (a.topic !== b.topic) return false
    let aParent = xParent ? xParent.get(id) : a.parentId
    if (aParent !== b.parentId) return false
    if (a.expanded === false ? b.expanded !== false : b.expanded === false) return false
  }
  return true
}
