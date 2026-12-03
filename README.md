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

## Discrete list-item selection

Besides the regular text-selection commands, the module can move
several list items at once, even when they are not contiguous. Use
[`ListItemSelection`](#schema-list.ListItemSelection) to hold a set of
whole list items addressed by the positions directly before each item
node. The positions may come from different lists and nesting depths;
they are normalized to document order, deduplicated, and when a parent
item and one of its descendants are both given, only the parent is
kept because the whole subtree moves with it.

```javascript
import {ListItemSelection} from "prosemirror-schema-list"

// `positions` are document positions directly before list_item nodes.
let selection = ListItemSelection.create(state.doc, positions)
let next = state.apply(state.tr.setSelection(selection))
```

The selection exposes the normalized positions as `items`, one
[selection range](https://prosemirror.net/docs/ref/#state.SelectionRange)
per item in `ranges`, and outermost `from`/`to` boundaries (with
`anchor == from` and `head == to`). Its `content()` is a closed slice
of the complete selected items, without any unselected content between
them, and it round-trips through `toJSON` (JSON type `"listItems"`)
and `Selection.fromJSON`, `eq`, bookmarks and `Selection.map`. Mapped
selections keep only items that still exist; items inserted at the
boundaries are not selected, and when every selected item is deleted
the selection falls back to an ordinary text selection.

Two commands operate exclusively on this selection type and return
`false` (without dispatching) for any other selection:

- `sinkSelectedListItems(itemType)` indents each adjacent group of
  selected items under the nearest unselected preceding sibling,
  reusing that item's trailing sublist when it already has one of the
  same list type. A group without a preceding sibling rejects the whole
  command.
- `liftSelectedListItems(itemType)` lifts each group one level using
  the same structure rules as `liftListItem`, attaching the siblings
  after a group to the group's last item. Items of an outermost list
  cannot be lifted into paragraphs, so such a group rejects the whole
  command.

Groups are taken from the tree at the start of the operation and
processed back to front, so moves never change another group's
membership. Feasibility of every group is checked before anything is
dispatched: a successful command dispatches exactly one transaction and
a failed one dispatches none, even during a dispatch-less query.

```javascript
import {sinkSelectedListItems, liftSelectedListItems} from "prosemirror-schema-list"

sinkSelectedListItems(schema.nodes.list_item)(state, dispatch)
liftSelectedListItems(schema.nodes.list_item)(state, dispatch)
```

The existing text-selection commands (`sinkListItem`, `liftListItem`,
and so on) are unchanged and continue to handle regular selections.

