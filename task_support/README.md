Run `node task_support/run.cjs baseline` with Node and Chrome/Chromium.
Set CHROME_BIN to the browser executable if it is not in a standard location.
No npm install is needed. The browser is an external toolchain, not a cached application dependency.

`build.cjs` follows the original build/fragments/source-references.js and original wrappers.
It produces .task-build/knockout.cjs for Node and .task-build/knockout.js for script tags.
Edit the production modules in src; rebuild before opening a page.

The baseline exercises existing synchronous computation, normal form bindings, and cleanup.
It also demonstrates that an ordinary async evaluator currently publishes its Promise
and does not subscribe to observable reads after await. This is a capability witness,
not a claim that the original synchronous API promises asynchronous tracking.

After implementing the async option, add examples/async-quote.html and
test/async-computed.test.cjs. Export async functions tracking, settlement, lifecycle,
and browser, each accepting (check, {ko, browser}). Call the supplied check methods
for assertions; an empty group fails. The browser helper accepts an HTML path and
an uppercase marker. The HTML must create <pre id="result">PENDING</pre>, and replace
its contents with the marker followed by a space and diagnostic data only after
its real assertions finish. The helper fails on a missing result, unfinished script,
browser crash, wrong marker, or timeout. A target test should use browser(...) and
assert actual DOM outputs, not merely the presence of a test page or marker string.

Run `node task_support/run.cjs target`. The initial source intentionally lacks the new API,
the target tests and the new example; the baseline is not evidence for the new behavior.
The target runner also uses consumer.cjs to exercise a simple async computed through
its public API (0 to 6 to 12 and disposal). It does not replace the requested deep tests.
The browser group must successfully invoke the supplied browser helper at least once.
