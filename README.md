**This repository has moved to https://code.haverbeke.berlin/prosemirror/prosemirror-schema-list**

# prosemirror-schema-list

[ [**WEBSITE**](https://prosemirror.net) | [**ISSUES**](https://code.haverbeke.berlin/prosemirror/prosemirror/issues) | [**FORUM**](https://discuss.prosemirror.net) | [**CHANGELOG**](https://code.haverbeke.berlin/prosemirror/prosemirror-schema-list/src/branch/main/CHANGELOG.md) ]

This is a [schema module](https://prosemirror.net/docs/ref/#schema-list) for [ProseMirror](https://prosemirror.net).
ProseMirror is a well-behaved rich semantic content editor based on
contentEditable, with support for collaborative editing and custom
document schemas.

This [module](https://prosemirror.net/docs/ref/#schema-list) exports
schema elements and commands for including lists in a ProseMirror
editor.

The [project page](https://prosemirror.net) has more information, a
number of [examples](https://prosemirror.net/examples/) and the
[documentation](https://prosemirror.net/docs/).

This code is released under an
[MIT license](https://code.haverbeke.berlin/prosemirror/prosemirror/src/branch/main/LICENSE).
There's a [forum](http://discuss.prosemirror.net) for general
discussion and support requests, and the
[bug tracker](https://code.haverbeke.berlin/prosemirror/prosemirror/issues)
is the place to report issues.

We aim to be an inclusive, welcoming community. To make that explicit,
we have a [code of
conduct](http://contributor-covenant.org/version/1/1/0/) that applies
to communication around the project.

## Selecting and moving several list items

For interfaces where the user Ctrl-clicks several list entries and then
indents or outdents them together, the module exports a discrete
`ListItemSelection` selection type alongside the regular commands.

`ListItemSelection.create(doc, positions)` takes the positions directly
before the selected `list_item` nodes. The items may live in different
lists and at different nesting depths. Positions are sorted and
deduplicated, and when both an item and one of its descendants are
selected the descendant is dropped — the ancestor's whole subtree moves
as one unit. Invalid input (an empty array, an out-of-range position, a
position inside a node, or one that does not point at a list item)
throws a `RangeError`.

The selection exposes the normalized positions as `items`, one
[`SelectionRange`](https://prosemirror.net/docs/ref/#state.SelectionRange)
per whole selected item in `ranges`, outer `from`/`to` bounds (with
`anchor == from` and `head == to`), and a closed `content()` slice that
contains only the selected items. It round-trips through `toJSON` /
`Selection.fromJSON` (JSON type `"listItems"`), supports `eq`, and
provides a bookmark. Mapping it through a transaction drops deleted
items without selecting whatever replaced them; newly inserted boundary
items are not selected, and when every item is deleted it falls back to
a normal text selection near the mapped head.

```javascript
import {ListItemSelection, sinkSelectedListItems,
        liftSelectedListItems} from "prosemirror-schema-list"

// Positions directly before the list item nodes for B and D.
let positions = [posOfB, posOfD]
let selection = ListItemSelection.create(state.doc, positions)
state = state.apply(state.tr.setSelection(selection))

// Sink every selected group one level. Adjacent selected items in the
// same list move as one group; each group is appended to the nested
// sub-list at the end of its nearest unselected preceding sibling,
// reusing an existing same-type sub-list like sinkListItem does.
sinkSelectedListItems(schema.nodes.list_item)(
  state, tr => { state = state.apply(tr) })

// Lift the groups back up one level. Outer-most list items cannot be
// lifted into paragraphs, in which case the whole command is rejected.
liftSelectedListItems(schema.nodes.list_item)(
  state, tr => { state = state.apply(tr) })
```

In a flat list A/B/C/D/E with B and D selected, sinking produces:

```
- A
  - B
- C
  - D
- E
```

Both commands only handle a `ListItemSelection`; with an ordinary
selection they return `false` and leave `sinkListItem` /
`liftListItem` to handle the continuous text selection. A command
checks every group before changing anything: if any group cannot be
moved (for example an outer-most item asked to lift, or a schema that
rejects nested lists), it returns `false` and dispatches nothing. On
success it dispatches a single transaction, and the resulting selection
is still a `ListItemSelection` whose `items` point at the moved items
tracked by position, even when several items contain identical text.

A runnable version of the A/B/C/D/E example lives in
[`examples/list-items.mjs`](./examples/list-items.mjs); its `runDemo()`
returns `{before, after, selectedTexts}`.
