# Style workbench

The `lib/` directory is the upstream published CommonJS production code. `src/` is its source counterpart, included for reference. There is no build dependency and no Babel installation is needed; edit the runnable production code for this export.

Run `node task_support/baseline.cjs` for the original parser/modifier/serializer checks. It does not run a browser or validate new scoped editing behavior. Run `node task_support/build-demo.cjs`, then open `examples/index.html` in a browser for the existing editor. React and ReactDOM UMD distributions and their MIT licenses are included locally.

The future regression entry is `tests/scoped-overrides.cjs`, exporting `run(check)`. Run it with `node task_support/run-target.cjs`; the runner requires a completion message and at least one assertion. `task_support/load-ui.cjs` loads the real CommonJS UI with the local React distribution. Node tests using it must explicitly supply any DOM/CSSOM they need; a substitute does not prove browser style semantics.
