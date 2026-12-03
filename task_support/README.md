# Local reading-component checks

Run `node task_support/run.mjs baseline` with Node.js 20 or later. The fixed production CFI code and View CFI methods run against the bundled slimdom 4.3.5 XML DOM. There is no npm installation or network service. The HTMLElement adapter only allows constructing View for its CFI methods; it does not simulate a renderer, text walker, SVG geometry, layout, or annotation lifecycle.

The source export contains the reflowable, preloaded-book-object component path: View, Paginator, CFI, progress, overlays, text walking, search and TTS. File-format loaders and their optional ZIP/PDF dependencies are not included. Pass a book object like the one in `browser-baseline.mjs`; do not call `makeBook(file)` in this export. Root package.json is preserved as upstream metadata, and its development build dependencies are not needed here.

`node task_support/browser.mjs baseline` is an additional browser diagnostic. It opens local Blob chapters through the actual View/Paginator and checks drawing and chapter reload, but availability depends on Chrome/Chromium. Set CHROME_BIN to the executable when it is not in a standard location. The browser runs in a disposable profile and uses file URLs, so no local listening port or account is required.

`node task_support/run.mjs target` requires the new `tests/annotation-anchors.mjs`, then invokes that module in Chrome/Chromium with the same browser driver. Export `async function run(check)` and use `await check.group(name, async () => {...})` and `check.ok(condition, message)`. The required groups are capture, global-candidates and view-lifecycle, each with at least three successful assertions. Missing or empty files fail before launching the browser; missing exports, skipped groups and empty groups fail in the shared check module. `check.observe(name, value)` adds diagnostic output without counting as an assertion.

The XML DOM dependency is vendored in task_support/vendor/slimdom.js with its MIT license. Browser tests do not use that DOM replacement; they use native browser DOM and layout.
