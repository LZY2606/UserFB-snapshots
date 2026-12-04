**This repository has moved to https://code.haverbeke.berlin/codemirror/merge**

# @codemirror/merge [![NPM version](https://img.shields.io/npm/v/@codemirror/merge.svg)](https://www.npmjs.org/package/@codemirror/merge)

[ [**WEBSITE**](https://codemirror.net/) | [**DOCS**](https://codemirror.net/docs/ref/#merge) | [**ISSUES**](https://code.haverbeke.berlin/codemirror/dev/issues) | [**FORUM**](https://discuss.codemirror.net/) | [**CHANGELOG**](https://code.haverbeke.berlin/codemirror/merge/src/branch/main/CHANGELOG.md) ]

This package implements a merge interface for the
[CodeMirror](https://codemirror.net/) code editor.

The [project page](https://codemirror.net/) has more information, a
number of [examples](https://codemirror.net/examples/) and the
[documentation](https://codemirror.net/docs/ref/#merge).

This code is released under an
[MIT license](https://code.haverbeke.berlin/codemirror/merge/tree/main/LICENSE).

We aim to be an inclusive, welcoming community. To make that explicit,
we have a [code of
conduct](http://contributor-covenant.org/version/1/1/0/) that applies
to communication around the project.

## Usage

A split merge view can be created like this:

```javascript
import {MergeView} from "@codemirror/merge"
import {EditorView, basicSetup} from "codemirror"
import {EditorState} from "@codemirror/state"

let doc = `one
two
three
four
five`

const view = new MergeView({
  a: {
    doc,
    extensions: basicSetup
  },
  b: {
    doc: doc.replace(/t/g, "T") + "\nSix",
    extensions: [
      basicSetup,
      EditorView.editable.of(false),
      EditorState.readOnly.of(true)
    ]
  },
  parent: document.body
})
```

## Base-aware conflicts（共同版本感知）

Pass a fixed common version as `base` to turn the side-by-side view into a
three-way, conflict-aware merge. Documents `a` and `b` are then understood as
two documents edited from that same `base`. The ordinary two-side diff
highlighting (`chunks`, the per-chunk revert buttons and chunk navigation)
keeps working exactly as before; on top of that, the view projects the
overlapping edits that genuinely need a human choice, marks them in both
editors, lists them in a conflict bar with **保留左侧** / **保留右侧**
buttons, and provides cyclic per-conflict navigation.

`base` is fixed for the lifetime of a `MergeView` and is not part of
`reconfigure`. When `base` is omitted, the view behaves exactly like the
classic two-side merge and none of the base-conflict API below is exposed.

```javascript
import {MergeView} from "@codemirror/merge"

const base = "abcdef\n"
const view = new MergeView({
  base,                       // the shared common version (UTF-16 coordinates)
  a: {doc: "aXXdef\n"},       // left document, edited from base
  b: {doc: "abYYeZ\n"},       // right document, edited from base
  parent: document.body
})

// view.conflictsPrecise === true
// view.conflicts[0] === {
//   baseFrom: 1, baseTo: 4,   // group covers base offsets [1, 4) == "bcd"
//   fromA: 1, toA: 3,         // A's actual replaceable interval == "XX"
//   fromB: 1, toB: 4          // B's actual replaceable interval == "bYY"
// }

// "保留左侧" (keep document A) — the same call the button makes.
// It sends exactly one transaction to B; A and everything outside the
// conflict group are untouched. B's unilateral f -> Z edit at base
// offset 5 is preserved:
view.acceptConflict(0, "a")
view.b.state.doc.toString() // => "aXXeZ\n"
```

### Conflict model

Conflicts are computed from `diff(base, side)` edit segments in **common-base
UTF-16 coordinates** — never from the whole-line chunks of the direct
a-vs-b diff. Two cross-side segments are associated only when:

- two non-empty base intervals intersect strictly
  (`max(from) < min(to)`);
- an insertion point lies strictly inside the other side's non-empty
  interval; or
- both sides insert at the same base position.

Intervals that only touch at an endpoint are **not** associated.
Associations are transitively closed into groups; a group's
`baseFrom`/`baseTo` is the smallest base range covered by its segments.
If applying the group's edits yields identical content on both sides
(including the same bilateral edit), the group is dropped from
`conflicts`. Single-side edits and identical bilateral edits still appear
as ordinary diff chunks but never enter conflict navigation.

The public API on a `base`-enabled view is:

- `view.conflictsPrecise: boolean` — `false` when the configured
  `diffConfig.scanLimit` budget forced the diff onto its crude fallback.
  Crude blocks are never published as conflicts: `conflicts` is empty and
  every accept/navigation action is disabled (the panel shows a precision
  warning).
- `view.conflicts: readonly BaseConflict[]` — frozen, ordered by base
  position. Each item is
  `{baseFrom, baseTo, fromA, toA, fromB, toB}` where the A/B ranges are the
  real half-open intervals that replace the group on that side.
- `view.acceptConflict(index, "a" | "b"): boolean` — keeps the chosen
  side's group content and writes it into the opposite editor with one
  transaction. Returns `false` and dispatches nothing when the index is
  unknown or the projection is not precise.
- `view.goToConflict(direction: -1 | 1, side: "a" | "b"): boolean` —
  cycles the main selection of the given document side through the current
  conflicts starting from that side's main cursor. A cursor inside a group
  skips it; with a single group its start is selected; with no conflicts
  it returns `false`. The selection is collapsed to the target group's
  start and scrolled into view.

The conflict bar buttons use the same `acceptConflict` path. Their labels
are position-based (`保留左侧` / `保留右侧`) with accessible `aria-label`s;
after `reconfigure({orientation: "b-a"})` (or constructing with
`orientation: "b-a"`), the left button keeps document `b` and the right
button keeps document `a`, so labels always match the visible layout.

A runnable end-to-end demo lives in
[`examples/base-conflicts.mjs`](examples/base-conflicts.mjs)
(`runDemo()` returns `{beforeA, beforeB, afterA, afterB, remaining}`);
the assertion suite is
[`test/base-conflicts.mjs`](test/base-conflicts.mjs) with the
`projection`, `interaction` and `precision` groups.

Or a unified view like this:

```javascript
import {EditorView, basicSetup} from "codemirror"
import {unifiedMergeView} from "@codemirror/merge"

const view = new EditorView({
  parent: document.body,
  doc: "one\ntwo\nthree\nfour",
  extensions: [
    basicSetup,
    unifiedMergeView({
      original: "one\n...\nfour"
    })
  ]
})
```
