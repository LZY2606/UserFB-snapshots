# Hebrew displayCalendar fixture

This directory contains the real-DOM verification page for the `displayCalendar`
adapter layer implemented in `../../src/utils/calendars.ts` and wired into
`../../src/index.ts`.

## Files

- `hebrew-calendar.html` — demo + self-check page. It shows, side by side:
  - the Gregorian submit value of the original input (`name="range_dates"`,
    always `YYYY-MM-DD` / range join),
  - the visible `altInput` value interpreted in the active display calendar
    (numeric Hebrew `Y-M-D`, 1-based canonical month ordinal),
  - the current calendar label badge and a Gregorian/Hebrew switch,
  - a single picker for manual Hebrew input (valid commit + strict rejection),
  - a disable/minDate/maxDate mapping demo.
  The page runs the assertion suite in `hebrew-page.js` and writes
  `HEBREW_PAGE_OK:<assertion count>` (or `HEBREW_PAGE_FAIL:<n>`) into `#result`.
- `hebrew-page.js` — the demo wiring and the in-page contract suite (76+
  assertions: pinned mappings, Adar I/II order, cross-year continuous panels,
  calendar switch with unchanged range dates and no extra `onChange`, strict
  input rejection, keyboard/click interaction, Gregorian disable mapping).
- `flatpickr.bundle.js` — self-contained classic-script bundle of `src/`
  (produced by `build-bundle.mjs` with the TypeScript compiler shipped in
  `../typescript.cjs`; no network or calendar library).
- `flatpickr.css` — compiled from `../../src/style/flatpickr.styl` +
  `_vars.styl` with Stylus.
- `build-bundle.mjs` — regenerates `flatpickr.bundle.js`:
  `node task_support/fixtures/build-bundle.mjs`.

## Run the real browser check

With Chrome/Chromium installed (or `CHROME_BIN` pointing at one):

```sh
node task_support/browser.mjs task_support/fixtures/hebrew-calendar.html HEBREW_PAGE_OK
```

`browser.mjs` drives the page over CDP and asserts the `#result` marker and a
clean page exception log; its receipt is written to
`task_support/browser-last.json`.

The adapter-level contracts (the required deliverable) live in
`../contracts.mjs` and run with:

```sh
node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs
```
