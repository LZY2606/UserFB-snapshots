import {Fragment, Node, NodeRange, NodeType, ResolvedPos, Slice} from "prosemirror-model"
import {Mappable, ReplaceAroundStep, Transform, canJoin, liftTarget} from "prosemirror-transform"
import {Command, EditorState, Selection, SelectionBookmark, SelectionRange, Transaction} from "prosemirror-state"

/// A selection that points at a set of whole list items, possibly
/// living in different lists and at different nesting depths. The
/// positions in [`items`](#schema-list.ListItemSelection.items) always
/// point directly before the selected list item nodes, in document
/// order.
export class ListItemSelection extends Selection {
  /// The normalized positions (directly before the selected nodes) of
  /// the selected list items, in document order.
  readonly items: readonly number[]

  constructor($anchor: ResolvedPos, $head: ResolvedPos, items: readonly number[],
              ranges?: readonly SelectionRange[]) {
    super($anchor, $head, ranges)
    this.items = items
  }

  /// The outermost lower boundary of the selection (directly before
  /// the first selected item). The anchor always equals `from`.
  get from(): number { return this.$anchor.pos }

  /// The outermost upper boundary of the selection (directly after the
  /// last selected item). The head always equals `to`.
  get to(): number { return this.$head.pos }

  /// Resolved outermost lower boundary. `ranges` still holds one range
  /// per selected item, so this intentionally does not follow the base
  /// class' `ranges[0]` lookup.
  get $from(): ResolvedPos { return this.$anchor }

  /// Resolved outermost upper boundary.
  get $to(): ResolvedPos { return this.$head }

  /// Create a list-item selection from an array of positions pointing
  /// directly before list item nodes. The positions are sorted and
  /// deduplicated, and items nested inside another selected item are
  /// dropped, since moving an item moves its whole subtree with it.
  /// Throws a `RangeError` when the array is empty, a position is out
  /// of bounds or points inside a node, or the node after a position
  /// is not a list item.
  static create(doc: Node, positions: readonly number[]): ListItemSelection {
    if (!positions.length) throw new RangeError("ListItemSelection requires at least one position")
    let items: number[] = []
    for (let pos of positions.slice().sort((a, b) => a - b)) {
      if (!Number.isInteger(pos) || pos < 0 || pos > doc.content.size)
        throw new RangeError(`Position ${pos} is out of range for ListItemSelection`)
      let $pos = doc.resolve(pos)
      // A position directly before a node has no text offset and the
      // node directly at that position is a child of the resolved
      // parent. Anything inside a node fails this test.
      let node = $pos.textOffset == 0 ? doc.nodeAt(pos) : null
      if (!node || !isListItemNode($pos, node))
        throw new RangeError(`Position ${pos} does not point directly before a list item`)
      if (items.length && items[items.length - 1] == pos) continue
      // Drop items nested inside another, already selected item: the
      // whole subtree moves with its ancestor.
      if (items.length && items[items.length - 1] + doc.nodeAt(items[items.length - 1])!.nodeSize > pos)
        continue
      items.push(pos)
    }
    return buildListItemSelection(doc, items)
  }

  eq(other: Selection): boolean {
    return other instanceof ListItemSelection &&
           other.items.length == this.items.length &&
           other.items.every((pos, i) => pos == this.items[i])
  }

  /// The selected content as a closed slice holding, in document
  /// order, the complete selected items. Unselected content between
  /// selected items is not part of the slice.
  content(): Slice {
    let doc = this.$anchor.doc, content = Fragment.empty
    for (let pos of this.items)
      content = content.append(Fragment.from(doc.nodeAt(pos)!))
    return new Slice(content, 0, 0)
  }

  map(doc: Node, mapping: Mappable): Selection {
    return this.getBookmark().map(mapping).resolve(doc)
  }

  getBookmark(): SelectionBookmark {
    return new ListItemBookmark(this.items.slice(), this.head)
  }

  toJSON() {
    return {type: "listItems", items: this.items.slice()}
  }

  static fromJSON(doc: Node, json: any): ListItemSelection {
    if (!json || !Array.isArray(json.items) ||
        json.items.some((pos: any) => typeof pos != "number"))
      throw new RangeError("Invalid input for ListItemSelection.fromJSON")
    return ListItemSelection.create(doc, json.items)
  }
}

Selection.jsonID("listItems", ListItemSelection as any)

/// Structural test matching the predicate used by the list commands:
/// the node is a block wrapper whose first child is a block-level
/// textblock (the item's leading paragraph), and the containing list
/// holds items of the same type. Works without knowing the schema's
/// node names, and rejects plain paragraphs and list nodes.
function isListItemNode($pos: ResolvedPos, node: Node): boolean {
  let parent = $pos.parent
  return node.isBlock && !node.inlineContent &&
         !!node.firstChild && node.firstChild.isBlock && node.firstChild.inlineContent &&
         node.type != parent.type &&
         !!parent.firstChild && parent.firstChild.type == node.type
}

class ListItemBookmark implements SelectionBookmark {
  constructor(readonly items: number[], readonly head: number) {}

  map(mapping: Mappable): SelectionBookmark {
    let items: number[] = []
    for (let pos of this.items) {
      let mapped = mapping.mapResult(pos, 1)
      // Keep surviving items (including ones adjacent to an insertion),
      // but drop anything whose node was actually removed.
      if (!mapped.deleted && !mapped.deletedAcross) items.push(mapped.pos)
    }
    if (!items.length)
      return new FallbackBookmark(mapping.mapResult(this.head, 1).pos)
    return new ListItemBookmark(items, mapping.map(this.head, 1))
  }

  resolve(doc: Node): Selection {
    let valid: number[] = []
    for (let pos of this.items) {
      let node = doc.nodeAt(pos)
      if (node && isListItemNode(doc.resolve(pos), node)) valid.push(pos)
    }
    if (valid.length) return buildListItemSelection(doc, normalizeItems(doc, valid))
    return Selection.near(doc.resolve(this.items.length ? this.items[0] : this.head))
  }
}

class FallbackBookmark implements SelectionBookmark {
  constructor(readonly pos: number) {}
  map(mapping: Mappable): SelectionBookmark {
    return new FallbackBookmark(mapping.map(this.pos))
  }
  resolve(doc: Node): Selection {
    return Selection.near(doc.resolve(this.pos))
  }
}

/// Sort, deduplicate, and drop items nested inside another selected
/// item. The positions are assumed to point directly before list
/// items.
function normalizeItems(doc: Node, positions: readonly number[]): number[] {
  let items: number[] = []
  for (let pos of positions.slice().sort((a, b) => a - b)) {
    if (items.length && items[items.length - 1] == pos) continue
    if (items.length && items[items.length - 1] + doc.nodeAt(items[items.length - 1])!.nodeSize > pos)
      continue
    items.push(pos)
  }
  return items
}

function buildListItemSelection(doc: Node, items: number[]): ListItemSelection {
  let ranges = items.map(pos => {
    let $from = doc.resolve(pos)
    let $to = doc.resolve(pos + $from.nodeAfter!.nodeSize)
    return new SelectionRange($from, $to)
  })
  return new ListItemSelection(ranges[0].$from, ranges[ranges.length - 1].$to, items, ranges)
}

interface SelectedGroup {
  /// The list node directly containing the selected items.
  list: Node
  /// Depth of that list node in the document.
  depth: number
  /// Child indices of the selected items within the list.
  indices: number[]
  /// Positions directly before the selected items.
  positions: number[]
}

/// Split the selected items into groups of adjacent siblings, based
/// on the tree as it exists when the operation starts.
function computeGroups(doc: Node, selection: ListItemSelection): SelectedGroup[] {
  let groups: SelectedGroup[] = []
  for (let pos of selection.items) {
    let $pos = doc.resolve(pos)
    // The resolved position sits inside the list, directly before the
    // item.
    let depth = $pos.depth
    let list = $pos.node(depth)
    let index = $pos.index(depth)
    let last = groups[groups.length - 1]
    if (last && last.list === list && last.depth == depth &&
        last.indices[last.indices.length - 1] == index - 1) {
      last.indices.push(index)
      last.positions.push(pos)
    } else {
      groups.push({list, depth, indices: [index], positions: [pos]})
    }
  }
  return groups
}

/// Command that moves the items held in a
/// [`ListItemSelection`](#schema-list.ListItemSelection) one level
/// deeper. Each adjacent group is nested under the nearest
/// unselected preceding sibling, reusing that item's trailing
/// same-type sublist when it has one. Returns false for any other
/// selection type or when a group has no usable preceding item.
export function sinkSelectedListItems(itemType: NodeType): Command {
  return function(state: EditorState, dispatch?: (tr: Transaction) => void) {
    let selection = state.selection
    if (!(selection instanceof ListItemSelection)) return false
    // A full trial transform decides feasibility, so even a query
    // detects schema rejections of any of the groups.
    if (!runSink(new Transform(state.doc), selection, itemType)) return false
    if (!dispatch) return true
    let tr = state.tr
    runSink(tr, selection, itemType)
    dispatch(tr.scrollIntoView())
    return true
  }
}

/// Command that lifts the items held in a
/// [`ListItemSelection`](#schema-list.ListItemSelection) one level up,
/// following the same structure rules as
/// [`liftListItem`](#schema-list.liftListItem): sibling items after a
/// lifted group become children of the group's last item. Items in an
/// outermost list cannot be lifted to paragraphs, so such a group
/// rejects the whole command. Returns false for other selection
/// types.
export function liftSelectedListItems(itemType: NodeType): Command {
  return function(state: EditorState, dispatch?: (tr: Transaction) => void) {
    let selection = state.selection
    if (!(selection instanceof ListItemSelection)) return false
    if (!runLift(new Transform(state.doc), selection, itemType)) return false
    if (!dispatch) return true
    let tr = state.tr
    runLift(tr, selection, itemType)
    dispatch(tr.scrollIntoView())
    return true
  }
}

/// Apply the sink transform. Returns false (without leaving partial
/// changes in the caller's transaction) when any group cannot be
/// moved; the passed transform is discarded in that case.
function runSink(base: Transform, selection: ListItemSelection, itemType: NodeType): boolean {
  let groups = computeGroups(base.doc, selection)
  for (let group of groups) {
    if (group.list.firstChild!.type != itemType) return false
    if (group.indices[0] == 0) return false
    let beforeItem = group.list.child(group.indices[0] - 1)
    if (beforeItem.type != itemType) return false
    let nestedBefore = !!(beforeItem.lastChild && beforeItem.lastChild.type == group.list.type)
    if (!nestedBefore &&
        !beforeItem.contentMatchAt(beforeItem.childCount).matchType(group.list.type))
      return false
  }
  // Back to front: groups come from the original tree, and newly
  // created adjacency must not change another group's destination.
  for (let i = groups.length - 1; i >= 0; i--) {
    let group = groups[i]
    let before = base.mapping.map(group.positions[0], 1)
    let lastPos = group.positions[group.positions.length - 1]
    let lastIndex = group.indices[group.indices.length - 1]
    let after = base.mapping.map(lastPos + group.list.child(lastIndex).nodeSize, -1)
    let listType = base.doc.resolve(before).parent.type
    let targetItem = group.list.child(group.indices[0] - 1)
    let nestedBefore = !!(targetItem.lastChild && targetItem.lastChild.type == group.list.type)
    let inner = Fragment.from(nestedBefore ? itemType.create() : null)
    let slice = new Slice(
      Fragment.from(itemType.create(null, Fragment.from(listType.create(null, inner)))),
      nestedBefore ? 3 : 1, 0)
    let result = base.maybeStep(new ReplaceAroundStep(
      before - (nestedBefore ? 3 : 1), after, before, after, slice, 1, true))
    if (result.failed) return false
  }
  if (base instanceof Transaction)
    base.setSelection(mapSelection(base, selection))
  return true
}

/// Apply the lift transform. Returns false when a group cannot be
/// lifted, most importantly items of an outermost list, which would
/// have to become paragraphs.
function runLift(base: Transform, selection: ListItemSelection, itemType: NodeType): boolean {
  let groups = computeGroups(base.doc, selection)
  for (let group of groups) {
    if (group.list.firstChild!.type != itemType) return false
    // An item of an outermost list would be turned into a paragraph;
    // reject the whole operation up front.
    if (group.depth < 2) return false
    let $first = base.doc.resolve(group.positions[0])
    if ($first.node(group.depth - 1).type != itemType) return false
  }
  for (let i = groups.length - 1; i >= 0; i--) {
    let group = groups[i]
    let before = base.mapping.map(group.positions[0], 1)
    let lastIndex = group.indices[group.indices.length - 1]
    let lastPos = group.positions[group.positions.length - 1]
    let end = base.mapping.map(lastPos + group.list.child(lastIndex).nodeSize, -1)
    // Recompute the containing list's content end from the current
    // tree: earlier groups (processed back to front) may have split the
    // original list, so the original end position no longer applies.
    let $before = base.doc.resolve(before)
    let depth = $before.depth
    let endOfList = $before.end(depth)
    if (end < endOfList) {
      // Siblings after the lifted group become children of its last
      // item, matching liftListItem's liftToOuterList.
      let parent = $before.node(depth)
      let result = base.maybeStep(new ReplaceAroundStep(
        end - 1, endOfList, end, endOfList,
        new Slice(Fragment.from(itemType.create(null, parent.copy())), 1, 0), 1, true))
      if (result.failed) return false
      endOfList = base.mapping.map(endOfList, -1)
    }
    let range = new NodeRange(base.doc.resolve(before), base.doc.resolve(endOfList), depth)
    let target = liftTarget(range)
    if (target == null) return false
    try {
      base.lift(range, target)
      let $after = base.doc.resolve(base.mapping.map(end, -1) - 1)
      if (canJoin(base.doc, $after.pos) && $after.nodeBefore!.type == $after.nodeAfter!.type)
        base.join($after.pos)
    } catch (_) {
      return false
    }
  }
  if (base instanceof Transaction)
    base.setSelection(mapSelection(base, selection))
  return true
}

/// Map the original item positions through the transform and rebuild
/// a list-item selection over the surviving, still-valid items.
function mapSelection(tr: Transform, selection: ListItemSelection): Selection {
  let items: number[] = []
  for (let pos of selection.items) {
    let mapped = tr.mapping.mapResult(pos, 1)
    if (mapped.deleted || mapped.deletedAcross) continue
    let node = tr.doc.nodeAt(mapped.pos)
    if (node && isListItemNode(tr.doc.resolve(mapped.pos), node)) items.push(mapped.pos)
  }
  if (!items.length) return Selection.near(tr.doc.resolve(tr.mapping.map(selection.head, 1)))
  return buildListItemSelection(tr.doc, normalizeItems(tr.doc, items))
}
