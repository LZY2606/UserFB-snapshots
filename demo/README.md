# preserveSelection browser demo

`selection.html` exercises morphdom's new `preserveSelection` option in a real
browser. It does two things:

1. Runs the exact same behavioural cases as `task_support/contracts.mjs`
   (`task_support/selection-cases.mjs`) against the real DOM/Selection APIs.
2. Drives a small `contenteditable` editor where wrapping/unwrapping markup
   morphs the DOM while the caret stays on the same logical characters.

On success the page writes `TARGET_CASES_OK:<n>` into `#result`, where `n` is
the number of assertions actually executed. Any failure writes `FAILED: ...`.

## Run it

Headless, through the provided helper:

```sh
node task_support/browser.mjs demo/selection.html TARGET_CASES_OK
```

The helper reads the marker, requires a real page assertion count, records
browser cleanup in `task_support/browser-last.json`, and exits non-zero on
failure. Set `CHROME_BIN` if Chrome/Chromium is not at the default macOS path.

Or just open `demo/selection.html` in a browser; the page is self-contained and
imports `src/` directly (the source modules now carry explicit `.js` import
extensions, so no build step or import map is needed).

## What to look for

- Put the caret inside `quick` in the first line and click **Bold "quick"**:
  the `<span>` becomes `<strong>` in the DOM, but `Selection.anchorNode` still
  maps to the same characters in the new tree.
- Select backwards (drag right-to-left, or select from a later block to an
  earlier one) and run a format change: the anchor/focus roles are preserved
  (`setBaseAndExtent` is used instead of a collapsed/sorted Range).
- The second line ends in an emoji surrogate pair: carets never land between
  the two UTF-16 halves.
