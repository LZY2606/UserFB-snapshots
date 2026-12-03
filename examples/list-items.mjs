import {Schema} from 'prosemirror-model'
import {EditorState} from 'prosemirror-state'
import * as list from '../.task-build/schema-list.js'

const schema = new Schema({nodes: {
  doc: {content: 'block+'},
  paragraph: {content: 'inline*', group: 'block'},
  text: {group: 'inline'},
  ordered_list: {...list.orderedList, content: 'list_item+', group: 'block'},
  bullet_list: {...list.bulletList, content: 'list_item+', group: 'block'},
  list_item: {...list.listItem, content: 'paragraph block*'}
}})

const paragraph = text => schema.nodes.paragraph.create(null, schema.text(text))
const listItem = text => schema.nodes.list_item.create(null, [paragraph(text)])

function findItemPositions(doc) {
  let positions = []
  doc.descendants((node, pos) => {
    if (node.type.name === 'list_item') positions.push(pos)
  })
  return positions
}

/// Build a five-item list, select only B and D with a
/// ListItemSelection, and sink them one level. Returns the document
/// states before and after the move, together with the texts of the
/// still-selected items.
export function runDemo() {
  let doc = schema.nodes.doc.create(null, [
    schema.nodes.bullet_list.create(null, ['A', 'B', 'C', 'D', 'E'].map(listItem))
  ])
  let [, bPos, , dPos] = findItemPositions(doc)

  let state = EditorState.create({
    doc,
    selection: list.ListItemSelection.create(doc, [bPos, dPos])
  })
  let before = state.doc.toJSON()

  list.sinkSelectedListItems(schema.nodes.list_item)(state, tr => {
    state = state.apply(tr)
  })

  let after = state.doc.toJSON()
  let selectedTexts = state.selection.items.map(pos => state.doc.nodeAt(pos).firstChild.textContent)
  return {before, after, selectedTexts}
}
