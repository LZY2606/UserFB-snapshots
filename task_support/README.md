Use Node 20 or later. Restore the bundled runtime packages with
`tar -xzf task_support/vendor.tgz`, then run:

```
node --loader ./task_support/loader.mjs task_support/baseline.mjs
node --loader ./task_support/loader.mjs task_support/run-target.mjs
```

The second command requires the future implementation, five named scenarios
in `test/handoff.test.mjs`, and `examples/handoff.mjs`. It currently fails.
Register each scenario with `scenario(name, async assert => { ... })` imported
from `task_support/check.mjs`. Use the supplied Node strict assert interface.
Missing scenarios, zero assertions, failures, early exit and a missing example
all fail the runner. It checks execution, not the semantic completeness of tests.

`browser.mjs` offers LinkeDOM, execution of inline scripts from complete write
chunks, and a manual requestAnimationFrame queue. It does not emulate a network
HTML parser, browser layout, or browser hydration. Its only DOM compatibility
adapter adds NodeIterator.referenceNode while preserving native traversal.
Use browser().window for Event, MutationObserver and other DOM constructors.
For a browser module that refers to document or MutationObserver globals, set
them from that window in the test before importing the module. No bridge
implementation is provided here.

The production source files and package.json are upstream originals. The loader
handles their ESM syntax and one extensionless import without changing them.
The complete source closure is under src; the original package build/test
toolchain is not bundled. Runtime packages, their metadata and license files
are in vendor.tgz, which is sufficient without npm install.
