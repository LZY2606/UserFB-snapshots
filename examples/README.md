# PopupSession manual example

A two-document demo of the optional `PopupSession`:

- `index.html` — main document with the toolbar and a live status panel
  (currently open layers and `activeElement` in both documents).
- `frame.html` — a second, same-origin document rendered inside an iframe;
  the edit dialog can be relocated into its portal container.
- `app.mjs` — builds a three-layer logical tree: an edit `Modal` with a
  child confirm `Modal` and a child `Dropdown`, all attached to one
  `PopupSession`.
- `build.mjs` — emits a browser-loadable ESM bundle into `bundle/` from the
  real TypeScript sources (vendored ESM dependencies are inlined, so no
  import map, bundler install or online service is needed).

## Run

```sh
node examples/build.mjs
# then open examples/index.html directly in a browser (file:// works),
# or serve the repository with any static file server
```

A headless smoke check of the generated bundle (open → Escape → parent
stays open → Escape again → close) runs with:

```sh
node --import ./task_support/register.mjs examples/smoke.mjs
```

## What to try

1. Show the edit dialog, then the confirm box or the dropdown. Opening a
   child layer never closes the parent while they share a session.
2. Press Escape repeatedly: the dropdown closes first and returns focus to
   its button; another Escape then closes the deepest modal.
3. Tick *veto confirm-box hide* and press Escape: the whole close sequence
   stays untouched (classes, aria, focus, backdrop and scroll lock); remove
   the veto and press Escape again to close.
4. Relocate the edit dialog into the iframe document. Keyboard events fired
   in the main document no longer control it; only the iframe document does.
   The status panel keeps showing the open layers and `activeElement` of
   both documents.
5. Start an IME composition in the edit dialog input: Escape and arrow keys
   are locked until `compositionend`, even after the dialog was relocated
   into the iframe document.
