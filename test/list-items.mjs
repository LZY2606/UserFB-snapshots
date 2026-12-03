import {Schema, Slice} from 'prosemirror-model'
import {EditorState, TextSelection, Selection} from 'prosemirror-state'
import * as list from '../.task-build/schema-list.js'

const schema = new Schema({nodes: {
  doc: {content: 'block+'},
  paragraph: {content: 'inline*', group: 'block'},
  text: {group: 'inline'},
  ordered_list: {...list.orderedList, content: 'list_item+', group: 'block'},
  bullet_list: {...list.bulletList, content: 'list_item+', group: 'block'},
  list_item: {...list.listItem, content: 'paragraph block*'}
}, marks: {em: {}}})

const p = text => schema.nodes.paragraph.create(null, schema.text(text))
const li = (text, children) =>
  schema.nodes.list_item.create(null, [p(text), ...(children ? [children] : [])])
const ul = (...items) => schema.nodes.bullet_list.create(null, items)
const ol = (...items) => schema.nodes.ordered_list.create(null, items)
const doc = (...blocks) => schema.nodes.doc.create(null, blocks)

function itemPos(d, text, nth = 0) {
  let found = []
  d.descendants((n, pos) => {
    if (n.type.name === 'list_item' && n.firstChild.textContent === text) found.push(pos)
  })
  if (!(nth in found)) throw new Error(`list item ${text} not found`)
  return found[nth]
}

function allItemPos(d) {
  let found = []
  d.descendants((n, pos) => { if (n.type.name === 'list_item') found.push(pos) })
  return found
}

function stateWith(d, positions) {
  return EditorState.create({doc: d, selection: list.ListItemSelection.create(d, positions)})
}

function apply(state, command) {
  command(state, tr => { state = state.apply(tr) })
  return state
}

const outerTexts = d => d.firstChild.content.content.map(n => n.firstChild.textContent)

/// Tests for ListItemSelection itself: construction, normalization,
/// ranges, content slice, eq, JSON and bookmarks.
export function selection(assert) {
  // Normalization: document order, dedupe, ancestor items swallow
  // their selected descendants.
  let d = doc(ul(li('A', ul(li('B'))), li('C'), li('D')))
  let pa = itemPos(d, 'A'), pb = itemPos(d, 'B'), pc = itemPos(d, 'C'), pd = itemPos(d, 'D')
  let sel = list.ListItemSelection.create(d, [pd, pb, pc, pa, pa])
  assert.deepEqual(sel.items, [pa, pc, pd])

  // anchor/head/from/to describe the outermost bounds; ranges cover
  // each selected item individually.
  assert.equal(sel.anchor, sel.from)
  assert.equal(sel.head, sel.to)
  assert.equal(sel.from, pa)
  assert.equal(sel.to, pd + d.nodeAt(pd).nodeSize)
  assert.equal(sel.ranges.length, 3)
  assert.deepEqual(sel.ranges.map(r => r.$from.pos), [pa, pc, pd])

  // content() is a closed slice of the complete items without any
  // unselected content in between.
  let slice = sel.content()
  assert.ok(slice instanceof Slice)
  assert.equal(slice.openStart, 0)
  assert.equal(slice.openEnd, 0)
  assert.deepEqual(slice.content.content.map(n => n.firstChild.textContent), ['A', 'C', 'D'])

  // Invalid construction always raises RangeError.
  assert.throws(() => list.ListItemSelection.create(d, []), RangeError)
  assert.throws(() => list.ListItemSelection.create(d, [d.content.size + 1]), RangeError)
  assert.throws(() => list.ListItemSelection.create(d, [-1]), RangeError)
  assert.throws(() => list.ListItemSelection.create(d, [pa + 1]), RangeError)
  assert.throws(() => list.ListItemSelection.create(d, [pa + 2]), RangeError)

  // eq compares the normalized item positions.
  let same = list.ListItemSelection.create(d, [pd, pc, pa])
  assert.ok(sel.eq(same))
  let fewer = list.ListItemSelection.create(d, [pa, pc])
  assert.ok(!sel.eq(fewer))

  // JSON round trip keeps the discrete selection and uses type listItems.
  let json = sel.toJSON()
  assert.equal(json.type, 'listItems')
  let restored = Selection.fromJSON(d, json)
  assert.ok(restored instanceof list.ListItemSelection)
  assert.ok(restored.eq(sel))

  // A bookmark maps and resolves back to the same selection.
  let bookmark = sel.getBookmark()
  assert.equal(typeof bookmark.map, 'function')
  assert.ok(bookmark.resolve(d).eq(sel))
}

/// Tests for sink/lift structure semantics across discrete groups,
/// nesting levels and identical text.
export function structure(assert) {
  // Discrete groups sink under their own nearest preceding sibling;
  // D must not end up under A.
  let d = doc(ul(...['A', 'B', 'C', 'D', 'E'].map(t => li(t))))
  let s = apply(stateWith(d, [itemPos(d, 'B'), itemPos(d, 'D')]),
                list.sinkSelectedListItems(schema.nodes.list_item))
  assert.deepEqual(outerTexts(s.doc), ['A', 'C', 'E'])
  assert.deepEqual(s.doc.firstChild.child(0).lastChild.content.content
                   .map(n => n.firstChild.textContent), ['B'])
  assert.deepEqual(s.doc.firstChild.child(1).lastChild.content.content
                   .map(n => n.firstChild.textContent), ['D'])
  assert.deepEqual(s.selection.items.map(x => s.doc.nodeAt(x).firstChild.textContent), ['B', 'D'])

  // Nested lift keeps the trailing sibling subtree under the last
  // lifted item.
  let d2 = doc(ul(li('A', ul(li('B'), li('C'), li('D'))), li('E')))
  let s2 = apply(stateWith(d2, [itemPos(d2, 'C')]),
                 list.liftSelectedListItems(schema.nodes.list_item))
  assert.deepEqual(outerTexts(s2.doc), ['A', 'C', 'E'])
  assert.equal(s2.doc.firstChild.child(1).lastChild.firstChild.firstChild.textContent, 'D')
  assert.deepEqual(s2.selection.items.map(x => s2.doc.nodeAt(x).firstChild.textContent), ['C'])

  // Selecting a parent and a descendant only moves the parent, whole
  // subtree included.
  let d3 = doc(ul(li('A', ul(li('B'), li('C'))), li('D')))
  let sel3 = list.ListItemSelection.create(d3, [itemPos(d3, 'B'), itemPos(d3, 'A')])
  assert.deepEqual(sel3.items, [itemPos(d3, 'A')])
  let s3 = apply(stateWith(d3, [itemPos(d3, 'D')]),
                 list.liftSelectedListItems(schema.nodes.list_item))
  assert.deepEqual(outerTexts(s3.doc), ['A', 'D'])
  assert.deepEqual(s3.doc.firstChild.firstChild.lastChild.content.content
                   .map(n => n.firstChild.textContent), ['B', 'C'])

  // Items with identical text are tracked by position, never confused.
  let d4 = doc(ul(li('A', ul(li('X')))), ul(li('C', ul(li('X')))))
  let xPositions = [itemPos(d4, 'X', 0), itemPos(d4, 'X', 1)]
  let s4 = apply(stateWith(d4, xPositions),
                 list.liftSelectedListItems(schema.nodes.list_item))
  assert.deepEqual(s4.selection.items.map(x => s4.doc.nodeAt(x).firstChild.textContent), ['X', 'X'])
  let lists = []
  s4.doc.descendants(n => { if (n.type.name === 'bullet_list') lists.push(n) })
  assert.deepEqual(lists[0].content.content.map(n => n.firstChild.textContent), ['A', 'X'])
  assert.deepEqual(lists[1].content.content.map(n => n.firstChild.textContent), ['C', 'X'])

  // Sinking reuses an existing same-type trailing sublist instead of
  // creating a new one.
  let d5 = doc(ul(li('A', ul(li('X'))), li('B')))
  let s5 = apply(stateWith(d5, [itemPos(d5, 'B')]),
                 list.sinkSelectedListItems(schema.nodes.list_item))
  let a5 = s5.doc.firstChild.firstChild
  assert.equal(a5.childCount, 2)
  assert.deepEqual(a5.lastChild.content.content.map(n => n.firstChild.textContent), ['X', 'B'])

  // Two lift groups in one list are processed back to front using the
  // original grouping; newly created adjacency does not regroup them.
  let d6 = doc(ul(li('A', ul(li('B'), li('C'), li('D'), li('E')))))
  let s6 = apply(stateWith(d6, [itemPos(d6, 'B'), itemPos(d6, 'D')]),
                 list.liftSelectedListItems(schema.nodes.list_item))
  assert.deepEqual(outerTexts(s6.doc), ['A', 'B', 'D'])
  assert.deepEqual(s6.doc.firstChild.child(1).lastChild.content.content
                   .map(n => n.firstChild.textContent), ['C'])
  assert.deepEqual(s6.doc.firstChild.child(2).lastChild.content.content
                   .map(n => n.firstChild.textContent), ['E'])
  assert.deepEqual(s6.selection.items.map(x => s6.doc.nodeAt(x).firstChild.textContent), ['B', 'D'])
}

/// Atomicity, mapping and bookmark behavior under edits and failures.
export function atomic(assert) {
  // A successful command dispatches exactly once and a failed one
  // never dispatches.
  let d = doc(ul(...['A', 'B', 'C', 'D', 'E'].map(t => li(t))))
  let state = stateWith(d, [itemPos(d, 'B'), itemPos(d, 'D')])
  let dispatches = 0
  assert.equal(list.sinkSelectedListItems(schema.nodes.list_item)(
    state, tr => { dispatches++; state = state.apply(tr) }), true)
  assert.equal(dispatches, 1)

  // Outermost items cannot be lifted: whole command rejected, no
  // dispatch, document untouched.
  let d2 = doc(ul(li('A'), li('B')))
  let state2 = stateWith(d2, [itemPos(d2, 'A'), itemPos(d2, 'B')])
  let dispatches2 = 0
  assert.equal(list.liftSelectedListItems(schema.nodes.list_item)(
    state2, () => { dispatches2++ }), false)
  assert.equal(dispatches2, 0)
  assert.ok(state2.doc.eq(d2))

  // One illegal group makes the whole operation fail, even while
  // another group would be legal; a following normal operation still
  // works.
  let d3 = doc(ul(li('A'), li('B')), ul(li('C'), li('D')))
  let state3 = stateWith(d3, [itemPos(d3, 'B'), itemPos(d3, 'C')])
  assert.equal(list.sinkSelectedListItems(schema.nodes.list_item)(state3), false)
  let state3b = stateWith(d3, [itemPos(d3, 'B')])
  let dispatches3 = 0
  assert.equal(list.sinkSelectedListItems(schema.nodes.list_item)(
    state3b, tr => { dispatches3++; state3b = state3b.apply(tr) }), true)
  assert.equal(dispatches3, 1)

  // Plain text selections are never handled by the new commands.
  let textState = EditorState.create({doc: d, selection: TextSelection.create(d, itemPos(d, 'B') + 2)})
  assert.equal(list.sinkSelectedListItems(schema.nodes.list_item)(textState), false)
  assert.equal(list.liftSelectedListItems(schema.nodes.list_item)(textState), false)

  // Deleting one selected item drops only it; the mapped selection
  // still points at the surviving item by identity.
  let d4 = doc(ul(...['A', 'B', 'C'].map(t => li(t))))
  let sel4 = list.ListItemSelection.create(d4, [itemPos(d4, 'A'), itemPos(d4, 'C')])
  let tr4 = EditorState.create({doc: d4, selection: sel4}).tr
  tr4.delete(itemPos(d4, 'A'), itemPos(d4, 'A') + d4.nodeAt(itemPos(d4, 'A')).nodeSize)
  let mapped4 = sel4.map(tr4.doc, tr4.mapping)
  assert.ok(mapped4 instanceof list.ListItemSelection)
  assert.deepEqual(mapped4.items.map(x => tr4.doc.nodeAt(x).firstChild.textContent), ['C'])
  assert.ok(sel4.getBookmark().map(tr4.mapping).resolve(tr4.doc).eq(mapped4))

  // Deleting every selected item falls back to a normal selection and
  // never selects whatever occupies the old coordinates.
  let d5 = doc(ul(li('X'), li('Y')))
  let sel5 = list.ListItemSelection.create(d5, allItemPos(d5))
  let tr5 = EditorState.create({doc: d5, selection: sel5}).tr
  tr5.delete(allItemPos(d5)[0], allItemPos(d5)[1] + d5.nodeAt(allItemPos(d5)[1]).nodeSize)
  let mapped5 = sel5.map(tr5.doc, tr5.mapping)
  assert.ok(!(mapped5 instanceof list.ListItemSelection))
  let bookmarked5 = sel5.getBookmark().map(tr5.mapping).resolve(tr5.doc)
  assert.ok(!(bookmarked5 instanceof list.ListItemSelection))

  // Insertions at the selection boundaries keep the survivors and do
  // not select the newly inserted item.
  let d6 = doc(ul(...['A', 'B', 'C'].map(t => li(t))))
  let sel6 = list.ListItemSelection.create(d6, [itemPos(d6, 'B')])
  let tr6 = EditorState.create({doc: d6, selection: sel6}).tr
  tr6.insert(itemPos(d6, 'B'), li('NEW'))
  let mapped6 = sel6.map(tr6.doc, tr6.mapping)
  assert.ok(mapped6 instanceof list.ListItemSelection)
  assert.deepEqual(mapped6.items.map(x => tr6.doc.nodeAt(x).firstChild.textContent), ['B'])

  // Inline text insertion inside a selected item keeps the item
  // selected and reflects the new text.
  let tr7 = EditorState.create({doc: d6, selection: sel6}).tr
  tr7.insertText('Z', itemPos(d6, 'B') + 2)
  let mapped7 = sel6.map(tr7.doc, tr7.mapping)
  assert.deepEqual(mapped7.items.map(x => tr7.doc.nodeAt(x).firstChild.textContent), ['ZB'])
}
