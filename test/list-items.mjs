import assert from 'node:assert/strict'
import {Schema} from 'prosemirror-model'
import {EditorState, TextSelection, Selection} from 'prosemirror-state'
import {Mapping} from 'prosemirror-transform'
import * as list from '../.task-build/schema-list.js'

const schema = new Schema({
  nodes: {
    doc: {content: 'block+'},
    paragraph: {content: 'inline*', group: 'block'},
    text: {group: 'inline'},
    ordered_list: {...list.orderedList, content: 'list_item+', group: 'block'},
    bullet_list: {...list.bulletList, content: 'list_item+', group: 'block'},
    list_item: {...list.listItem, content: 'paragraph block*'}
  },
  marks: {
    em: {parseDOM: [{tag: 'i'}], toDOM: () => ['i', 0]}
  }
})

// A stricter schema whose list items cannot contain nested lists, so
// that sinking is rejected by schema fitting.
const flatSchema = new Schema({nodes: {
  doc: {content: 'block+'},
  paragraph: {content: 'inline*', group: 'block'},
  text: {group: 'inline'},
  bullet_list: {...list.bulletList, content: 'list_item+', group: 'block'},
  list_item: {...list.listItem, content: 'paragraph'}
}})

const p = (text, marks) => schema.nodes.paragraph.create(null, schema.text(text, marks))
const li = (text, children) =>
  schema.nodes.list_item.create(null, [p(text), ...(children ? [children] : [])])
const ul = (...items) => schema.nodes.bullet_list.create(null, items)
const ol = (...items) => schema.nodes.ordered_list.create(null, items)
const doc = (...blocks) => schema.nodes.doc.create(null, blocks)

function itemPos(d, text, nth = 0) {
  let seen = 0, found = -1
  d.descendants((node, pos) => {
    if (node.type.name === 'list_item' && node.firstChild.textContent === text && seen++ === nth)
      found = pos
  })
  if (found < 0) throw new Error(`list item ${text} not found`)
  return found
}
function allItemPos(d) {
  let out = []
  d.descendants((node, pos) => { if (node.type.name === 'list_item') out.push(pos) })
  return out
}
function stateWith(d, selection) {
  return EditorState.create({doc: d, selection})
}
function applyCmd(state, cmd) {
  let dispatches = 0
  let ok = cmd(state, tr => { dispatches++; state = state.apply(tr) })
  return {ok, dispatches, state}
}
// Compact rendering of a list node as nested arrays of paragraph texts.
function tree(node) {
  if (node.type.name === 'paragraph') return node.textContent
  return node.content.content.map(tree)
}
// All scenario documents hold a single top-level list.
const listTree = state => tree(state.doc.firstChild)

// ---------------------------------------------------------------------------
// selection: construction, normalization, ranges, content, eq, JSON, bookmark
// ---------------------------------------------------------------------------

export function selection(a) {
  // Discrete items across different lists and depths are normalized to
  // document order, and ranges/anchor/head describe the outer bounds while
  // each range covers one whole item.
  let d = doc(ul(li('A'), li('B', ul(li('C')))), ol(li('D')))
  let sel = list.ListItemSelection.create(d, [itemPos(d, 'D'), itemPos(d, 'C'), itemPos(d, 'A')])
  a.deepEqual(sel.items, [itemPos(d, 'A'), itemPos(d, 'C'), itemPos(d, 'D')])
  a.equal(sel.ranges.length, 3)
  a.equal(sel.ranges[0].$from.pos, itemPos(d, 'A'))
  a.equal(sel.ranges[0].$to.pos, itemPos(d, 'A') + d.nodeAt(itemPos(d, 'A')).nodeSize)
  a.equal(sel.anchor, sel.from)
  a.equal(sel.head, sel.to)
  a.equal(sel.from, itemPos(d, 'A'))
  a.equal(sel.to, itemPos(d, 'D') + d.nodeAt(itemPos(d, 'D')).nodeSize)

  // content() is a closed slice of exactly the selected full items, with
  // none of the unselected material between them.
  let slice = sel.content()
  a.equal(slice.openStart, 0)
  a.equal(slice.openEnd, 0)
  a.deepEqual(slice.content.content.map(n => n.firstChild.textContent), ['A', 'C', 'D'])

  // Parent and descendant selected together: the descendant is dropped and
  // the whole subtree travels with the parent. Duplicate positions and
  // out-of-order input are handled as well.
  let d2 = doc(ul(li('A', ul(li('B'))), li('C')))
  let posA = itemPos(d2, 'A'), posB = itemPos(d2, 'B')
  let parentSel = list.ListItemSelection.create(d2, [posB, posA, posA, posB])
  a.deepEqual(parentSel.items, [posA])
  a.equal(parentSel.ranges.length, 1)
  a.deepEqual(parentSel.content().content.content.map(n => n.firstChild.textContent), ['A'])

  // Invalid inputs all throw RangeError: empty, out of bounds, inside a
  // node, or pointing at a non list_item node.
  let d3 = doc(ul(li('A')))
  a.throws(() => list.ListItemSelection.create(d3, []), RangeError)
  a.throws(() => list.ListItemSelection.create(d3, [d3.content.size + 5]), RangeError)
  a.throws(() => list.ListItemSelection.create(d3, [itemPos(d3, 'A') + 1]), RangeError)
  a.throws(() => list.ListItemSelection.create(d3, [0]), RangeError)

  // eq and JSON round trip preserve the discrete selection, using the
  // listItems JSON type, including through EditorState serialization.
  let json = sel.toJSON()
  a.equal(json.type, 'listItems')
  let restored = Selection.fromJSON(d, json)
  a.ok(restored instanceof list.ListItemSelection)
  a.ok(restored.eq(sel))
  a.ok(sel.eq(restored))
  a.ok(!sel.eq(new list.ListItemSelection(d, [itemPos(d, 'A')])))
  let state = stateWith(d, sel)
  let stateBack = EditorState.fromJSON(
    {schema, plugins: []},
    JSON.parse(JSON.stringify(state.toJSON())))
  a.ok(stateBack.selection.eq(sel))

  // Bookmark keeps the discrete set and resolves back to the same items.
  let bookmark = sel.getBookmark()
  a.ok(bookmark.resolve(d).eq(sel))
}

// ---------------------------------------------------------------------------
// structure: grouped sink/lift semantics over the real document tree
// ---------------------------------------------------------------------------

export function structure(a) {
  // Discrete groups sink independently: B goes under A and D under C; D must
  // not be attached to A even though both moves happen in one command.
  let d = doc(ul(...['A', 'B', 'C', 'D', 'E'].map(t => li(t))))
  let r = applyCmd(stateWith(d, list.ListItemSelection.create(d, [itemPos(d, 'B'), itemPos(d, 'D')])),
                   list.sinkSelectedListItems(schema.nodes.list_item))
  a.equal(r.ok, true)
  a.equal(r.dispatches, 1)
  a.deepEqual(listTree(r.state),
    [['A', [['B']]], ['C', [['D']]], ['E']])
  a.ok(r.state.selection instanceof list.ListItemSelection)
  a.deepEqual(r.state.selection.items.map(q => r.state.doc.nodeAt(q).firstChild.textContent), ['B', 'D'])

  // A contiguous selected group sinks together and reuses an existing
  // same-type trailing sub-list of the predecessor.
  let d2 = doc(ul(li('A', ul(li('X'))), li('B'), li('C'), li('D')))
  let r2 = applyCmd(stateWith(d2, list.ListItemSelection.create(d2, [itemPos(d2, 'B'), itemPos(d2, 'C')])),
                    list.sinkSelectedListItems(schema.nodes.list_item))
  a.equal(r2.ok, true)
  a.deepEqual(listTree(r2.state), [['A', [['X'], ['B'], ['C']]], ['D']])
  // The reused nested list keeps its original bullet_list type.
  let nested = r2.state.doc.firstChild.firstChild.lastChild
  a.equal(nested.type.name, 'bullet_list')

  // A differently-typed trailing sub-list is preserved and a new nested list
  // of the parent list's type is created alongside it.
  let d2b = doc(ul(li('A', ol(li('X'))), li('B'), li('C')))
  let r2b = applyCmd(stateWith(d2b, list.ListItemSelection.create(d2b, [itemPos(d2b, 'B')])),
                     list.sinkSelectedListItems(schema.nodes.list_item))
  a.equal(r2b.ok, true)
  a.deepEqual(listTree(r2b.state), [['A', [['X']], [['B']]], ['C']])

  // Nested lift of a group with a trailing subtree: siblings after the group
  // attach to the last lifted item, mirroring liftListItem.
  let d3 = doc(ul(li('A', ul(li('B'), li('C'), li('D'))), li('E')))
  let r3 = applyCmd(stateWith(d3, list.ListItemSelection.create(d3, [itemPos(d3, 'C')])),
                    list.liftSelectedListItems(schema.nodes.list_item))
  a.equal(r3.ok, true)
  a.deepEqual(listTree(r3.state), [['A', [['B']]], ['C', [['D']]], ['E']])
  a.deepEqual(r3.state.selection.items.map(q => r3.state.doc.nodeAt(q).firstChild.textContent), ['C'])

  // Lifting a contiguous group keeps the group together and moves all
  // following siblings under its last item.
  let d4 = doc(ul(li('A', ul(li('B'), li('C'), li('D'), li('E')))))
  let r4 = applyCmd(stateWith(d4, list.ListItemSelection.create(d4, [itemPos(d4, 'B'), itemPos(d4, 'C')])),
                    list.liftSelectedListItems(schema.nodes.list_item))
  a.equal(r4.ok, true)
  a.deepEqual(listTree(r4.state), [['A'], ['B'], ['C', [['D'], ['E']]]])

  // Parent and descendant selected together: only the parent remains and its
  // entire subtree moves as one unit.
  let d5 = doc(ul(li('A', ul(li('B'))), li('C')))
  let r5 = applyCmd(
    stateWith(d5, list.ListItemSelection.create(d5, [itemPos(d5, 'A'), itemPos(d5, 'B')])),
    list.sinkSelectedListItems(schema.nodes.list_item))
  a.equal(r5.ok, false) // A is first in its list, nothing to sink into
  let d6 = doc(ul(li('Z'), li('A', ul(li('B'))), li('C')))
  let r6 = applyCmd(
    stateWith(d6, list.ListItemSelection.create(d6, [itemPos(d6, 'A'), itemPos(d6, 'B')])),
    list.sinkSelectedListItems(schema.nodes.list_item))
  a.equal(r6.ok, true)
  a.deepEqual(listTree(r6.state), [['Z', [['A', [['B']]]]], ['C']])
  a.deepEqual(r6.state.selection.items.map(q => r6.state.doc.nodeAt(q).firstChild.textContent), ['A'])

  // Item attributes and inline marks survive the moves.
  let marked = schema.nodes.list_item.createAndFill(null, [
    schema.nodes.paragraph.create(null, schema.text('M', [schema.mark('em')]))])
  let d7 = doc(ul(li('A'), marked))
  let r7 = applyCmd(stateWith(d7, list.ListItemSelection.create(d7, [itemPos(d7, 'M')])),
                    list.sinkSelectedListItems(schema.nodes.list_item))
  a.equal(r7.ok, true)
  let movedMarked = r7.state.doc.nodeAt(r7.state.selection.items[0])
  a.ok(movedMarked.firstChild.firstChild.marks.some(m => m.type.name === 'em'))

  // Groups live in different top-level lists: each is handled in its own
  // list with a single dispatch.
  let d8 = doc(ul(li('A'), li('B')), ol(li('C'), li('D')))
  let r8 = applyCmd(stateWith(d8, list.ListItemSelection.create(d8, [itemPos(d8, 'B'), itemPos(d8, 'D')])),
                    list.sinkSelectedListItems(schema.nodes.list_item))
  a.equal(r8.ok, true)
  a.equal(r8.dispatches, 1)
  a.deepEqual(tree(r8.state.doc),
    [[['A', [['B']]]], [['C', [['D']]]]])
  a.deepEqual(r8.state.selection.items.map(q => r8.state.doc.nodeAt(q).firstChild.textContent), ['B', 'D'])

  // Group membership follows the original tree: sinking B and E must put B
  // under A and E under D rather than chaining both under A.
  let d9 = doc(ul(...['A', 'B', 'C', 'D', 'E'].map(t => li(t))))
  let r9 = applyCmd(stateWith(d9, list.ListItemSelection.create(d9, [itemPos(d9, 'B'), itemPos(d9, 'E')])),
                    list.sinkSelectedListItems(schema.nodes.list_item))
  a.equal(r9.ok, true)
  a.deepEqual(listTree(r9.state),
    [['A', [['B']]], ['C'], ['D', [['E']]]])

  // Lifting across lists preserves nested list types and untouched subtrees.
  let d10 = doc(ul(li('A', ol(li('B'), li('C', ul(li('K'))))), li('L')),
                ul(li('X', ul(li('Y'), li('Z')))))
  let r10 = applyCmd(stateWith(d10, list.ListItemSelection.create(d10, [itemPos(d10, 'C'), itemPos(d10, 'Z')])),
                     list.liftSelectedListItems(schema.nodes.list_item))
  a.equal(r10.ok, true)
  a.deepEqual(tree(r10.state.doc.firstChild),
    [['A', [['B']]], ['C', [['K']]], ['L']])
  a.equal(r10.state.doc.firstChild.child(1).lastChild.type.name, 'bullet_list')
  a.equal(r10.state.doc.firstChild.child(0).lastChild.type.name, 'ordered_list')
  a.deepEqual(tree(r10.state.doc.child(1)), [['X', [['Y']]], ['Z']])
  a.deepEqual(r10.state.selection.items.map(q => r10.state.doc.nodeAt(q).firstChild.textContent), ['C', 'Z'])
}

// ---------------------------------------------------------------------------
// atomic: rejection, single dispatch, mapping/bookmark survival, identity
// ---------------------------------------------------------------------------

export function atomic(a) {
  // Ordinary selections are never handled by the new commands, and nothing
  // is dispatched while the original text-selection commands still work.
  let d = doc(ul(li('A'), li('B')))
  let textState = EditorState.create({
    doc: d, selection: TextSelection.create(d, itemPos(d, 'B') + 2, itemPos(d, 'B') + 3)})
  a.equal(list.sinkSelectedListItems(schema.nodes.list_item)(textState, () => { throw new Error('dispatch') }), false)
  a.equal(list.liftSelectedListItems(schema.nodes.list_item)(textState), false)
  let legacy = applyCmd(textState, list.sinkListItem(schema.nodes.list_item))
  a.equal(legacy.ok, true)

  // One illegal group rejects the whole operation for both query and
  // execute: an outer-most item can never be lifted into a paragraph, even
  // though another selected group could legally lift. No dispatch happens.
  let d2 = doc(ul(li('A', ul(li('B'))), li('C')))
  let mixed = list.ListItemSelection.create(d2, [itemPos(d2, 'A'), itemPos(d2, 'B')])
  let liftCmd = list.liftSelectedListItems(schema.nodes.list_item)
  a.equal(liftCmd(stateWith(d2, mixed)), false)
  let rejected = applyCmd(stateWith(d2, mixed), liftCmd)
  a.equal(rejected.ok, false)
  a.equal(rejected.dispatches, 0)
  // A normal operation on the untouched state still succeeds afterwards.
  let after = applyCmd(stateWith(d2, list.ListItemSelection.create(d2, [itemPos(d2, 'C')])),
                       list.sinkSelectedListItems(schema.nodes.list_item))
  a.equal(after.ok, true)
  a.deepEqual(listTree(after.state), [['A', [['B'], ['C']]]])

  // Schema fitting is checked for every group up front: when list items may
  // not contain nested lists, sinking is refused without dispatching.
  let fP = flatSchema.nodes.paragraph
  let fLi = flatSchema.nodes.list_item
  let fd = flatSchema.nodes.doc.create(null, flatSchema.nodes.bullet_list.create(null, [
    fLi.create(null, fP.create(null, flatSchema.text('A'))),
    fLi.create(null, fP.create(null, flatSchema.text('B')))
  ]))
  let fPositions = allItemPos(fd)
  let fstate = stateWith(fd, list.ListItemSelection.create(fd, [fPositions[1]]))
  let flat = applyCmd(fstate, list.sinkSelectedListItems(flatSchema.nodes.list_item))
  a.equal(flat.ok, false)
  a.equal(flat.dispatches, 0)

  // Selection.map and bookmark mapping keep only surviving items: deleting
  // one selected item drops it, deleting all of them falls back to a legal
  // ordinary selection that never points at a replacement item, and newly
  // inserted boundary items are not selected.
  let d3 = doc(ul(...['A', 'B', 'C'].map(t => li(t))))
  let sel3 = list.ListItemSelection.create(d3, [itemPos(d3, 'A'), itemPos(d3, 'C')])
  let tr = stateWith(d3, sel3).tr
  let cPos = itemPos(d3, 'C')
  tr.delete(cPos, cPos + d3.nodeAt(cPos).nodeSize)
  let mapped = sel3.map(tr.doc, tr.mapping)
  a.ok(mapped instanceof list.ListItemSelection)
  a.deepEqual(mapped.items.map(q => tr.doc.nodeAt(q).firstChild.textContent), ['A'])
  let bookmarked = sel3.getBookmark().map(tr.mapping).resolve(tr.doc)
  a.deepEqual(bookmarked.items.map(q => tr.doc.nodeAt(q).firstChild.textContent), ['A'])

  // A standalone real Mapping (not just tr.mapping) behaves the same.
  let standalone = new Mapping()
  standalone.appendMap(tr.steps[0].getMap())
  a.deepEqual(sel3.map(tr.doc, standalone).items, mapped.items)

  // Boundary insertion: a fresh item inserted before a selected item does
  // not become selected.
  let trIns = stateWith(d3, sel3).tr
  trIns.insert(itemPos(d3, 'A'), ul(li('Z')))
  let insMapped = sel3.map(trIns.doc, trIns.mapping)
  a.deepEqual(insMapped.items.map(q => trIns.doc.nodeAt(q).firstChild.textContent), ['A', 'C'])

  // Replacing a selected item with a brand-new item at the same coordinate
  // must not select the replacement; the other selected items survive.
  let d4 = doc(ul(...['A', 'B', 'C'].map(t => li(t))))
  let sel4 = list.ListItemSelection.create(d4, allItemPos(d4))
  let trRepl = stateWith(d4, sel4).tr
  let bPos = itemPos(d4, 'B')
  trRepl.replaceWith(bPos, bPos + d4.nodeAt(bPos).nodeSize, ul(li('NEW')))
  let replMapped = sel4.map(trRepl.doc, trRepl.mapping)
  a.ok(replMapped instanceof list.ListItemSelection)
  a.deepEqual(replMapped.items.map(q => trRepl.doc.nodeAt(q).firstChild.textContent), ['A', 'C'])

  // Deleting every selected item degrades to a normal text selection near
  // the mapped head, never a node selection on a substitute.
  let d5 = doc(ul(li('A'), li('B')))
  let sel5 = list.ListItemSelection.create(d5, allItemPos(d5))
  let trDel = stateWith(d5, sel5).tr
  trDel.delete(0, d5.content.size)
  let gone = sel5.map(trDel.doc, trDel.mapping)
  a.ok(!(gone instanceof list.ListItemSelection))
  a.ok(gone instanceof TextSelection)
  let goneBookmark = sel5.getBookmark().map(trDel.mapping).resolve(trDel.doc)
  a.ok(!(goneBookmark instanceof list.ListItemSelection))

  // Identity is positional, so duplicate item text never confuses tracking
  // after a real multi-group sink.
  let d6 = doc(ul(li('X'), li('X'), li('X'), li('X')))
  let xs = allItemPos(d6)
  let sel6 = list.ListItemSelection.create(d6, [xs[1], xs[3]])
  let r6 = applyCmd(stateWith(d6, sel6), list.sinkSelectedListItems(schema.nodes.list_item))
  a.equal(r6.ok, true)
  a.deepEqual(listTree(r6.state), [['X', [['X']]], ['X', [['X']]]])
  a.deepEqual(r6.state.selection.items.map(q => r6.state.doc.nodeAt(q).firstChild.textContent), ['X', 'X'])
  // The two tracked positions are the nested items, not the outer ones.
  for (let q of r6.state.selection.items)
    a.equal(r6.state.doc.resolve(q).node(r6.state.doc.resolve(q).depth).type.name, 'bullet_list')

  // A group without a predecessor rejects the whole command even when
  // another group is legal, and leaves the document untouched.
  let d7 = doc(ul(li('A'), li('B')), ul(li('C'), li('D')))
  let st7 = stateWith(d7, list.ListItemSelection.create(d7, [itemPos(d7, 'A'), itemPos(d7, 'D')]))
  let r7 = applyCmd(st7, list.sinkSelectedListItems(schema.nodes.list_item))
  a.equal(r7.ok, false)
  a.equal(r7.dispatches, 0)
  a.ok(r7.state.doc.eq(d7))

  // Inline text edits inside a selected item keep that item selected.
  let d8 = doc(ul(li('A'), li('B')))
  let sel8 = list.ListItemSelection.create(d8, [itemPos(d8, 'B')])
  let tr8 = stateWith(d8, sel8).tr.insertText('XY', itemPos(d8, 'B') + 2)
  let editMapped = sel8.map(tr8.doc, tr8.mapping)
  a.ok(editMapped instanceof list.ListItemSelection)
  a.deepEqual(editMapped.items.map(q => tr8.doc.nodeAt(q).firstChild.textContent), ['XYB'])

  // A bookmark survives a real multi-step history: sink the items, then
  // delete one of the moved items.
  let d9 = doc(ul(...['A', 'B', 'C'].map(t => li(t))))
  let r9 = applyCmd(
    stateWith(d9, list.ListItemSelection.create(d9, [itemPos(d9, 'B'), itemPos(d9, 'C')])),
    list.sinkSelectedListItems(schema.nodes.list_item))
  a.equal(r9.ok, true)
  let bookmark9 = r9.state.selection.getBookmark()
  let c9 = itemPos(r9.state.doc, 'C')
  let tr9 = r9.state.tr.delete(c9, c9 + r9.state.doc.nodeAt(c9).nodeSize)
  let resolved9 = bookmark9.map(tr9.mapping).resolve(tr9.doc)
  a.ok(resolved9 instanceof list.ListItemSelection)
  a.deepEqual(resolved9.items.map(q => tr9.doc.nodeAt(q).firstChild.textContent), ['B'])
}
