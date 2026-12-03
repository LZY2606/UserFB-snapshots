The unchanged TypeScript packages are compiled in memory with the bundled TypeScript 3.0.3 compiler. Node.js 18+ is the only required runtime; no npm install is needed. The command/plugin checks instantiate the real Application, Widget, ContextMenu, and CommandRegistry with a small non-rendering DOM shell. Geometry, browser event delivery, and UI rendering are outside this runner's scope.

Run `node task_support/run.cjs baseline` for existing command/application behavior. Run `node task_support/build.cjs` and open `examples/plugin-workbench.html` in a browser for the initial built-in command example.

`node task_support/run.cjs target` loads `test/plugin-lifecycle.js` and requires `runPluginTests(P, check)` with four assertion groups. That file is intentionally absent. Missing/empty scripts, absent groups, groups without assertions, rejected checks, unfinished promises and early process exit fail. The runner does not decide whether the assertions cover the whole work request.
