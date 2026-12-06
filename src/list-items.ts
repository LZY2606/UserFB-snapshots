import {ReplaceAroundStep, canJoin, liftTarget, Transform} from "prosemirror-transform"
import type {Mappable} from "prosemirror-transform"
import {Fragment, NodeRange, Slice} from "prosemirror-model"
import type {Node, NodeType} from "prosemirror-model"
import {Command, EditorState, Selection, SelectionRange, Transaction} from "prosemirror-state"
import type {SelectionBookmark} from "prosemirror-state"

const LIST_ITEM_TYPE = "list_item"

/// Validate a set of positions pointing directly before list item
/// nodes. Returns the positions, sorted in document order,
/// deduplicated, and with items whose selected ancestor is also in
/// the set removed (the ancestor's whole subtree moves with it).
function normalizePositions(doc: Node, positions: readonly number[]): number[] {
  if (!positions.length) throw new RangeError("ListItemSelection requires at least one position")
  let seen = new Set<number>()
  let entries: {pos: number, size: number}[] = []
  for (let pos of positions) {
    if (!Number.isInteger(pos) || pos < 0 || pos > doc.content.size)
      throw new RangeError(`Position ${pos} is out of range for a ListItemSelection`)
    if (seen.has(pos)) continue
    seen.add(pos)
    let node = doc.nodeAt(pos)
    if (!node || node.type.name != LIST_ITEM_TYPE)
      throw new RangeError(`Position ${pos} does not point directly before a list_item node`)
    entries.push({pos, size: node.nodeSize})
  }
  entries.sort((a, b) => a.pos - b.pos)
  // Drop an item when another selected item strictly contains it, so
  // that the ancestor selection moves the whole subtree as one unit.
  return entries
    .filter(entry => !entries.some(other => other.pos < entry.pos && entry.pos < other.pos + other.size))
    .map(entry => entry.pos)
}

/// A bookmark that preserves a discrete set of selected list items
/// across mappings, even when some of the items are deleted.
class ListItemBookmark implements SelectionBookmark {
  constructor(readonly items: readonly number[], readonly head: number) {}

  map(mapping: Mappable): SelectionBookmark {
    let items: number[] = []
    for (let pos of this.items) {
      let result = mapping.mapResult(pos, 1)
      if (!result.deleted) items.push(result.pos)
    }
    return new ListItemBookmark(items, mapping.map(this.head, 1))
  }

  resolve(doc: Node): Selection {
    let items = this.items.filter(pos => {
      let node = doc.nodeAt(pos)
      return node && node.type.name == LIST_ITEM_TYPE
    })
    if (items.length) return new ListItemSelection(doc, items)
    return Selection.near(doc.resolve(this.head))
  }
}

/// A selection holding a discrete set of whole list items, possibly
/// living in different lists or at different nesting depths. The
/// items are given as the positions directly before each list item
/// node. The selection does not cover the unselected content between
/// the items.
export class ListItemSelection extends Selection {
  /// The normalized positions directly before each selected list
  /// item, in document order.
  readonly items: readonly number[]

  constructor(doc: Node, items: readonly number[]) {
    let ranges = items.map(pos => {
      let $from = doc.resolve(pos)
      let node = $from.nodeAfter!
      return new SelectionRange($from, doc.resolve(pos + node.nodeSize))
    })
    super(ranges[0].$from, ranges[ranges.length - 1].$to, ranges)
    this.items = items
  }

  // The base class derives from/to from the first range, but for a
  // discrete multi-item selection the outer bounds span every range,
  // so expose those explicitly (anchor == from, head == to).
  get from(): number { return this.anchor }
  get to(): number { return this.head }

  /// Create a list item selection from an array of positions directly
  /// before the selected list items. Positions may come from
  /// different lists and nesting depths. They are sorted and
  /// deduplicated, and selected descendants of selected ancestors are
  /// removed. Throws a `RangeError` for empty input, out-of-range
  /// positions, positions inside nodes, or positions that do not point
  /// at a `list_item` node.
  static create(doc: Node, positions: readonly number[]): ListItemSelection {
    return new ListItemSelection(doc, normalizePositions(doc, positions))
  }

  /// The selected items as a closed slice, in document order. Unlike
  /// a regular text selection, unselected content sitting between the
  /// items is not included.
  content(): Slice {
    let doc = this.$anchor.node(0)
    return new Slice(Fragment.from(this.items.map(pos => doc.nodeAt(pos)!)), 0, 0)
  }

  eq(other: Selection): boolean {
    return other instanceof ListItemSelection &&
      other.items.length == this.items.length &&
      this.items.every((pos, i) => other.items[i] == pos)
  }

  /// Map the selection through a mapping. Items that were deleted are
  /// dropped (without selecting whatever replaced them), newly
  /// inserted boundary items are not selected, and surviving items
  /// keep their identity by position. When every item was deleted, a
  /// regular text selection near the mapped head is returned.
  map(doc: Node, mapping: Mappable): Selection {
    let items: number[] = []
    for (let pos of this.items) {
      let result = mapping.mapResult(pos, 1)
      if (result.deleted) continue
      let node = doc.nodeAt(result.pos)
      if (node && node.type.name == LIST_ITEM_TYPE) items.push(result.pos)
    }
    if (items.length) return new ListItemSelection(doc, items)
    return Selection.near(doc.resolve(mapping.map(this.head, 1)))
  }

  getBookmark(): SelectionBookmark {
    return new ListItemBookmark(this.items.slice(), this.head)
  }

  toJSON(): any {
    return {type: "listItems", items: this.items.slice()}
  }

  static fromJSON(doc: Node, json: any): ListItemSelection {
    if (!json || !Array.isArray(json.items) ||
        !json.items.every((pos: any) => typeof pos == "number"))
      throw new RangeError("Invalid input for ListItemSelection.fromJSON")
    return new ListItemSelection(doc, normalizePositions(doc, json.items))
  }
}

Selection.jsonID("listItems", ListItemSelection)

interface Group {
  /// Positions of the group's items in the original document.
  positions: number[]
  /// The list node that contains the group in the original tree.
  list: Node
  /// Index of the group's last item inside that list.
  lastIndex: number
}

/// Split the (normalized, document-ordered) item positions into
/// groups of adjacent items inside the same original list node.
function groupItems(doc: Node, items: readonly number[]): Group[] {
  let groups: Group[] = []
  for (let pos of items) {
    let $pos = doc.resolve(pos)
    // The position is directly before the item, so the list that
    // contains it is its parent node.
    let depth = $pos.depth
    let list = $pos.node(depth)
    let index = $pos.index(depth)
    let last = groups[groups.length - 1]
    if (last && last.list === list && last.lastIndex + 1 == index) {
      last.positions.push(pos)
      last.lastIndex = index
    } else {
      groups.push({positions: [pos], list, lastIndex: index})
    }
  }
  return groups
}

/// Resolve a group's current range in the (partially transformed)
/// document. Group membership comes from the original tree, but the
/// positions are mapped through the steps already applied.
function resolveGroupRange(tr: Transform, group: Group, itemType: NodeType): NodeRange | null {
  let positions = group.positions.map(pos => tr.mapping.map(pos, 1))
  let $from = tr.doc.resolve(positions[0])
  let lastPos = positions[positions.length - 1]
  let lastNode = tr.doc.nodeAt(lastPos)
  if (!lastNode || lastNode.type != itemType || $from.nodeAfter!.type != itemType) return null
  let $to = tr.doc.resolve(lastPos + lastNode.nodeSize)
  return new NodeRange($from, $to, $from.depth)
}

function tryStep(tr: Transform, step: ReplaceAroundStep): boolean {
  return !tr.maybeStep(step).failed
}

/// Apply one sink group, mirroring sinkListItem but for an arbitrary
/// contiguous group of selected items. Returns false when schema
/// rules reject the move.
function sinkGroup(tr: Transform, group: Group, itemType: NodeType): boolean {
  let range = resolveGroupRange(tr, group, itemType)
  if (!range) return false
  if (range.startIndex == 0) return false
  let parent = range.parent
  let nodeBefore = parent.child(range.startIndex - 1)
  if (nodeBefore.type != itemType) return false

  let nestedBefore = !!(nodeBefore.lastChild && nodeBefore.lastChild.type == parent.type)
  let inner = Fragment.from(nestedBefore ? itemType.create() : null)
  let slice = new Slice(
    Fragment.from(itemType.create(null, Fragment.from(parent.type.create(null, inner)))),
    nestedBefore ? 3 : 1, 0)
  let step = new ReplaceAroundStep(
    range.start - (nestedBefore ? 3 : 1), range.end,
    range.start, range.end, slice, 1, true)
  return tryStep(tr, step)
}

/// Apply one lift group using the structural semantics of
/// liftListItem's liftToOuterList, including attaching the siblings
/// after the group to the last lifted item. Outer-most items, which
/// would have to become paragraphs, are rejected.
function liftGroup(tr: Transform, group: Group, itemType: NodeType): boolean {
  let range = resolveGroupRange(tr, group, itemType)
  if (!range) return false
  // The list holding the group must itself be nested inside a list
  // item; otherwise lifting would turn the items into paragraphs.
  if (range.$from.node(range.depth - 1).type != itemType) return false

  let end = range.end
  let endOfList = range.$to.end(range.depth)
  if (end < endOfList) {
    // Siblings after the lifted items become children of the last
    // lifted item, exactly as in liftToOuterList.
    let step = new ReplaceAroundStep(
      end - 1, endOfList, end, endOfList,
      new Slice(Fragment.from(itemType.create(null, range.parent.copy())), 1, 0), 1, true)
    if (!tryStep(tr, step)) return false
    range = new NodeRange(tr.doc.resolve(range.$from.pos), tr.doc.resolve(endOfList), range.depth)
  }
  let target = liftTarget(range)
  if (target == null) return false
  try {
    tr.lift(range, target)
  } catch (_err) {
    return false
  }
  let $after = tr.doc.resolve(tr.mapping.map(end, -1) - 1)
  if (canJoin(tr.doc, $after.pos) && $after.nodeBefore && $after.nodeAfter &&
      $after.nodeBefore.type == $after.nodeAfter.type)
    tr.join($after.pos)
  return true
}

type Mode = "sink" | "lift"

/// Build the full transform for all groups on a trial basis. Groups
/// are processed from back to front according to the original tree,
/// so adjacency created by one move never reassigns another group.
/// Returns null (without touching any transaction) as soon as one
/// group cannot be performed, so that querying and executing both
/// judge the whole operation atomically.
function planMove(doc: Node, items: readonly number[], itemType: NodeType, mode: Mode): Transform | null {
  for (let pos of items) {
    let node = doc.nodeAt(pos)
    if (!node || node.type != itemType) return null
  }
  let groups = groupItems(doc, items)
  let tr = new Transform(doc)
  for (let i = groups.length - 1; i >= 0; i--) {
    let ok = mode == "sink" ? sinkGroup(tr, groups[i], itemType) : liftGroup(tr, groups[i], itemType)
    if (!ok) return null
  }
  return tr
}

function selectedCommand(mode: Mode, itemType: NodeType): Command {
  return function(state: EditorState, dispatch?: (tr: Transaction) => void) {
    let selection = state.selection
    if (!(selection instanceof ListItemSelection)) return false
    let planned = planMove(state.doc, selection.items, itemType, mode)
    if (!planned) return false
    if (!dispatch) return true

    let tr = state.tr
    for (let step of planned.steps) {
      let result = tr.maybeStep(step)
      if (result.failed) return false
    }
    let moved = selection.items.map(pos => tr.mapping.map(pos, 1))
    if (moved.some(pos => {
      let node = tr.doc.nodeAt(pos)
      return !node || node.type != itemType
    }))
      return false
    tr.setSelection(new ListItemSelection(tr.doc, moved))
    tr.scrollIntoView()
    dispatch(tr)
    return true
  }
}

/// Sink all items held in a [`ListItemSelection`](#schema-list.ListItemSelection)
/// one level deeper. Adjacent selected items in the same list are
/// moved together as a group; each group is appended to the nested
/// sub-list at the end of the nearest unselected preceding sibling
/// item (reusing an existing same-type sub-list, as
/// [`sinkListItem`](#schema-list.sinkListItem) does). The command
/// only handles `ListItemSelection` and returns false for ordinary
/// selections. It dispatches exactly once on success and never on
/// failure; even without a dispatch callback every group is checked.
export function sinkSelectedListItems(itemType: NodeType): Command {
  return selectedCommand("sink", itemType)
}

/// Lift all items held in a [`ListItemSelection`](#schema-list.ListItemSelection)
/// one level up. Adjacent selected items in the same list form a
/// group with the structural semantics of
/// [`liftListItem`](#schema-list.liftListItem), including moving the
/// siblings after the group under the last lifted item. Items in an
/// outer-most list cannot be lifted into paragraphs; if any group is
/// at the outer level the whole command is rejected. The command
/// only handles `ListItemSelection` and returns false for ordinary
/// selections, and dispatches exactly once on success.
export function liftSelectedListItems(itemType: NodeType): Command {
  return selectedCommand("lift", itemType)
}
