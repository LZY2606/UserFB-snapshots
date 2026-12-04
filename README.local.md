# Local ContentTools manuscript editor

This workspace ships the unmodified ContentTools browser distribution plus a
new **cross-paragraph find & replace** feature implemented directly in the
runtime source `build/content-tools.js` (no Grunt/Sass build is needed).
`README.upstream.md` is the original ContentTools documentation; the files in
`build/` are the executable, unminified production modules
(`content-tools.js`) and its stylesheet (`content-tools.min.css`).

## Offline test dependencies

Node 22 or later is sufficient. Extract the offline DOM dependency once:

```sh
tar -xzf task_support/vendor.tgz
```

Each dependency keeps its npm package metadata and license;
`task_support/dependency-lock.json` pins versions and integrity. No
`npm install` is required.

## Run the automated checks

The checks run the real production editor in happy-dom (they do not verify
Chromium rendering). The check context includes `assert`, `window`,
`document`, `editor`, `ContentTools`, `ContentEdit`, `ContentSelect` and
`HTMLString`. Each target group executes at least three assertions.

```sh
# Existing HTMLString / Enter-split / History paths (regression check).
node task_support/run.mjs baseline

# New feature checks: captures, paragraphs, history, panel.
node task_support/run.mjs target
```

`target` loads `task_support/target.test.mjs`, which exports the four async
groups `captures`, `paragraphs`, `history` and `panel` and prints
`DOCUMENT_REPLACE_OK` on success.

## Run the editor manually (browser)

The example page uses absolute paths (`/build/...`), so serve the **repository
root** with any static file server, for example:

```sh
# from the repository root
python3 -m http.server 8000
# or: npx --yes serve .
```

Then open:

```
http://localhost:8000/examples/document.html
```

No account or remote service is used. The page opens the editor directly in
editing mode and mounts the find & replace panel above the manuscript. The
panel is a real DOM component (`ContentTools.FindReplacePanel`) and the same
one used by the `panel` checks; its default values are the task's canonical
example:

- 正则 (pattern source): `(red) (blue)\n(green)` — type the backslash-n as
  two characters; the `\n` is the regex escape matching the virtual newline
  between paragraphs.
- 标志 (flags): optional, one or more of `i m s u` (commas/spaces are ignored
  by the panel).
- 替换串 (replacement): `$3` + a **real line break** (press Enter in the
  textarea) + `$2 $1`, i.e. `$3⏎$2 $1`.

Click **全部替换**. The two source paragraphs are reordered into two new
editable `<p>` elements: the first keeps the original `/x` link on `green`,
the second keeps italic `blue` and bold `red` (the inserted space inherits
the match's first non-newline character format, i.e. bold). The count line
shows the number of matches replaced. Click **重置示例文稿** to restore the
shipped markup and repeat the operation. Invalid regexes or replacement
references are shown in the panel error line and leave the document,
selection and history untouched.

## Programmatic API

```js
const count = editor.replaceAcrossParagraphs({
  pattern: '(red) (blue)\\n(green)', // regex source string
  flags: '',                          // subset of 'i','m','s','u'
  replacement: '$3\n$2 $1'            // '\n' here is a REAL newline
});
// count === 1
```

Behavior summary (see `task_support/target.test.mjs` for executable coverage):

- Within each region, maximal runs of consecutive plain `p` paragraphs form
  one decoded search text joined by one `\n`. Headings, lists, tables,
  images, paragraphs containing `br` and region boundaries are hard
  boundaries and are never matched or modified.
- Matching is left-to-right, non-overlapping; all matches are replaced and
  newly generated text is never re-scanned. Regex offsets are JavaScript
  UTF-16 offsets into the decoded text; HTML entities count as one decoded
  character and inline tags stay attached per character.
- Replacement supports `$$`, `$&` and `$1`–`$9`. `$&`/groups copy the
  original rich characters (deep-copied tags, so one group used twice yields
  two independent fragments). Unmatched legal groups are empty; unknown
  groups, other `$` escapes, invalid regexes and zero-length matches throw
  before any state changes.
- Real newlines in the replacement and paragraph separators inside capture
  groups create real paragraph boundaries (never `<br>` or literal `\n`).
  Merged paragraphs keep the starting paragraph's attributes; split
  paragraphs inherit them without copying `id`. Unaffected blocks are
  preserved.
- One call across any number of regions is a single history step: undo
  restores structure, formatting and the pre-call selection via the existing
  `ContentTools.History` / undo-tool path; redo restores the result; a
  no-match call adds no history. Focus moves to the end of the last replaced
  fragment, after which Enter split, Backspace merge and paste use the
  original ContentEdit paths.
