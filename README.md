# body-scroll-lock

Lock body scrolling while keeping touch scrolling alive inside overlay UI
(stacked mobile drawers, modals, flyouts), including nested scroll areas and
multi-touch gestures.

## Gesture model

- **Per-finger state.** Every finger is tracked in a `Map` keyed by
  `Touch.identifier`, instead of one shared `initialClientY`. Each gesture
  remembers its own origin, previous position and current direction.
- **Nested scroll chain.** On `touchmove` the lock walks from the touched node
  up through its ancestors to the lock boundary. The innermost scrollable
  element consumes the gesture first; when it reaches its top or bottom edge,
  the next scrollable ancestor takes over. Only when no element in the chain
  can scroll in the gesture's direction is `preventDefault()` called, so the
  page behind the drawer never follows the finger.
- **Direction per displacement.** Direction is derived from the latest move,
  so reversing the finger restores scrolling on the very next event.
- **Multi-touch.** Pinch-to-zoom and other two-finger gestures are never
  blocked by the single-finger lock. When one finger lifts, every surviving
  finger is re-baselined at its live position — a stale origin from the lifted
  finger (or from the gesture's own start) is never reused.
- **Scoped `allowTouchMove`.** The option still opts nodes out of the lock, but
  the verdict is captured per gesture for the node the finger landed on; it
  never leaks to other nodes or other gestures.
- **Stacked locks.** Listeners are attached once on `document` (capture phase),
  so two drawers can each hold a lock. Closing the inner drawer mid-gesture
  leaves the outer lock and the in-flight gesture intact. Body `overflow`,
  `padding-right` (scrollbar gap) and scroll position are restored only when
  the **last** lock is released. Repeated or unknown `enableBodyScroll` calls
  are no-ops and cannot clear other targets.

## API

```js
import {
  disableBodyScroll,
  enableBodyScroll,
  clearAllBodyScrollLocks,
} from 'body-scroll-lock';

disableBodyScroll(targetElement, {
  reserveScrollBarGap: true,
  allowTouchMove: el => el.dataset && el.dataset.allowScroll === 'true',
});
enableBodyScroll(targetElement);
clearAllBodyScrollLocks();
```

## Demo

Open `demo/index.html` in a mobile browser (or device emulation). It renders a
two-layer drawer with a nested scroll area, buttons for every lock/unlock path,
and runs its own synthetic-touch self-check on load, writing
`TOUCH_DEMO_OK:<assertion count>` into the on-page result panel.

## Build and test

The published bundles in `lib/` are regenerated from `src/bodyScrollLock.js`
without the original Babel toolchain:

```sh
node scripts/build.mjs           # lib/bodyScrollLock.{es6,esm,js,min.js}
```

The build uses the TypeScript compiler bundled in `task_support/` for ES5
lowering and `terser` for the minified UMD build. `terser` (and `jsdom` for
the headless demo run) are installed outside the repo; point `BSL_TOOLS` at a
directory containing them if they live elsewhere.

```sh
# Full event-sequence regression suite (no phone or browser required):
node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs

# Demo page self-check under a real DOM (jsdom with touch/layout shims):
node task_support/run-demo.mjs

# Additionally drive the demo through an installed Chromium:
BSL_RUN_CHROME=1 CHROME_BIN=/path/to/chrome \
  node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs
```

The contracts cover inner-to-boundary handoff, immediate direction reversal,
two-finger-to-one-finger re-baselining, interleaved lock release with a gesture
in flight, `clearAllBodyScrollLocks`, `preventDefault` counts, real
scrollable-ancestor selection, and overflow/padding/scroll-position restoration.
