Node.js 18 or later is required. No package installation is needed. TypeScript 5.9.3 is included under vendor/typescript with its license and notices.

Run `node task_support/baseline.cjs` to exercise the unchanged source. It verifies existing global variables, connections, executed JavaScript, JSON session recovery and deletion undo, then confirms local-binding support is absent. It does not implement or validate the requested extension.

`load-source.cjs` transpiles the real core, blocks and generator TypeScript in memory using the fixed compiler. It resolves production .js module imports to their corresponding .ts files. This is runtime transpilation, not a project-wide type check. It exports Blockly and javascriptGenerator for tests.

Add tests in `task_support/feature.test.cjs`; `node task_support/run-target.cjs` requires four passing node:test tests and eight tracked assertions. The initial feature test is deliberately absent.

For a browser example, `node task_support/build-browser.cjs` emits ESM under .task-build. Import the emitted core/blockly.js and needed blocks/*.js, import .task-build/en.js and call Blockly.setLocale before constructing the workspace. Set the workspace media option to the supplied media directory and disable sounds if unnecessary. Serve the workspace root with a local static server. The emitter supplies no local-variable implementation or browser example. No browser layout, dropdown rendering or warning UI was exercised by the author baseline.
