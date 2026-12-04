Run the unchanged production baseline with `node task_support/baseline.mjs`. Node 20+ is needed; runtime dependencies are vendored, so no install is needed.

Add contracts.mjs exporting async functions named identity, gesture, session, fields. Each gets `check`, with equal(actual, expected, message), ok(value, message), and throws(fn, error). Every group must execute at least two assertions; run-target.cjs fails for missing files, missing groups, empty groups and failed assertions. It cannot establish coverage or correctness of the assertions you write. Run `node task_support/run-target.cjs`.

The DOM host is Happy DOM 20.8.4. It uses a real DOM implementation but has no layout engine or native pointer capture. Optional HTTPS is disabled with throwing getters; the tests use no fetch/network. Timers can be advanced with host.clock.tick(ms); Promise/queueMicrotask remain genuine JS microtasks. No screen reader result is implied by DOM writes. Add a browser example using the actual production script and CSS, and report browser-only limitations.

Coloris baseline installs canvas-hex-host.mjs: the production code uses canvas only for CSS color normalization. This adapter accepts exactly #RRGGBB and the internal #000 reset, fails on other colors, and performs no drawing. It is baseline-only. Gradient target tests must use an actual browser Canvas or supply a documented faithful host for the supported colors; this file does not prove general CSS color parsing, layout, or pointer capture.

## Gradient target (`gradient: true`)

`contracts.mjs` exports four async functions — `identity`, `gesture`, `session`, `fields` — each invoked as `group(check)` where `check` provides `equal(actual, expected, message)`, `ok(value, message)` and `throws(fn, error)`. Run them with:

```
node task_support/run-target.cjs
```

The runner fails on missing files, missing groups, empty groups or failed assertions; `TARGET_OK groups=4 assertions=N` is printed on success.

What each group exercises through the real `src/coloris.js` entry, real DOM nodes and real dispatched events:

- `identity` — stable `data-stop-id` stop identities, ascending position / creation-order sorting, same-position hard edges, selection without field `input`, add/delete limits (2–8 stops) and successor/predecessor activation.
- `gesture` — Pointer Events drag with captured `pointerId`, `clientX` to 0–100 mapping/rounding/clipping against a fixed track rectangle, foreign-pointer rejection, repeated `up` idempotency, `pointercancel`/`lostpointercapture` position rollback that keeps color edits, keyboard moves (1%, Shift 10%, Home/End) and late events after stop removal or picker close.
- `session` — open without rewriting the authored string, first-edit canonicalization (lowercase 8-digit hex, fixed `90deg`), single bubbling `input` per edit, Escape whole-session restore (one restore `input`, no `change`), outside/close commit with one `change`, invalid values keeping the field with `aria-invalid` and refusing to open, cross-field commit/reopen and reentrant opens from `open`/`close` callbacks (last open owns the singleton).
- `fields` — plain single-color fields behaving exactly as the baseline, no leakage of stops/active color/options between plain and gradient sessions, every shared color control (swatch area, hue, alpha, swatches, color text) editing only the active stop by id, position field clamping/resync, field-side gradient preview and strict serialization.

The contract host supplies two documented substitutes because Happy DOM has no layout engine or native pointer capture:

1. **Fixed geometry.** `Element.offsetWidth/offsetHeight` for the color area and a stubbed `getBoundingClientRect()` on the stop track return fixed rectangles. Production code still performs the real rectangle-to-percentage math; only the browser's layout step is faked.
2. **Pointer capture adapter.** Tests dispatch standard `PointerEvent`s and rely on Happy DOM's own `Element.setPointerCapture`/`hasPointerCapture`/`releasePointerCapture`, which the production code calls through the standard APIs. No capture behavior is reimplemented in the test.

The contracts install a faithful canvas color host supporting exactly `#rgb`, `#rrggbb`, `#rrggbbaa` and `rgb()/rgba()` (documented Coloris syntaxes); it throws on anything else and never draws. Gradient hex stops are additionally parsed inside `coloris.js` without any canvas call, so stop editing does not depend on this host at all.

### Browser example and browser-only behavior

`examples/gradient.html` opens the actual production script and CSS with one plain field and two gradient fields side by side, including a real pointer drag on the stop track (native `setPointerCapture` and the track's live `getBoundingClientRect()`), an invalid-value refusal demo and an event log for `open`/`input`/`change`/`close`/`coloris:pick`.

The headless suite cannot verify: visual rendering of the gradients/swatches, real layout coordinates, native pointer capture and touch behavior, focus rings, or actual browser Canvas color parsing. Those paths are exercised only in a real browser via the example page. Serve the repository over any static server (for example `python3 -m http.server` from the repo root) and open `/examples/gradient.html`.

