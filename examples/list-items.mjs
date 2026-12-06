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
const item = text => schema.nodes.list_item.create(null, [paragraph(text)])
const bulletList = (...items) => schema.nodes.bullet_list.create(null, items)

function itemPosition(doc, text) {
  let found
  doc.descendants((node, pos) => {
    if (node.type.name === 'list_item' && node.firstChild.textContent === text) found = pos
  })
  return found
}

/// Build a flat A/B/C/D/E bullet list, Ctrl-select B and D with a
/// ListItemSelection, and sink both groups in one command. Returns the
/// document before and after the move, plus the texts of the items that
/// remain selected afterwards.
export function runDemo() {
  let before = schema.nodes.doc.create(null,
    bulletList(...['A', 'B', 'C', 'D', 'E'].map(item)))
  let selection = list.ListItemSelection.create(before,
    [itemPosition(before, 'B'), itemPosition(before, 'D')])
  let state = EditorState.create({doc: before, selection})

  let sink = list.sinkSelectedListItems(schema.nodes.list_item)
  if (!sink(state)) throw new Error('demo sink command was not applicable')
  sink(state, tr => { state = state.apply(tr) })

  let selectedTexts = state.selection.items
    .map(pos => state.doc.nodeAt(pos).firstChild.textContent)
  return {before, after: state.doc, selectedTexts}
}
