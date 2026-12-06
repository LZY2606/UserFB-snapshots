This module exports list-related schema elements and commands. The
commands assume lists to be nestable, with the restriction that the
first child of a list item is a plain paragraph.

These are the node specs:

@orderedList
@bulletList
@listItem

@addListNodes

Using this would look something like this:

```javascript
const mySchema = new Schema({
  nodes: addListNodes(baseSchema.spec.nodes, "paragraph block*", "block"),
  marks: baseSchema.spec.marks
})
```

The following functions are [commands](/docs/guide/#commands) and utilities:

@wrapInList
@wrapRangeInList
@splitListItem
@splitListItemKeepMarks
@liftListItem
@sinkListItem

For modifying several whole list items at once, as when Ctrl-clicking a
number of entries in the user interface, the module provides a discrete
selection type and two commands that operate on it:

@ListItemSelection
@sinkSelectedListItems
@liftSelectedListItems

A `ListItemSelection` is created with the positions directly before the
selected list item nodes. It may span different lists and nesting
depths. The two commands only act on such a selection — for an ordinary
text or node selection they return `false`, leaving the regular
`sinkListItem` and `liftListItem` commands to handle those.
