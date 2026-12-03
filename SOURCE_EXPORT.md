This export retains jmd's Electron and renderer source modules without changes.
The supported runtime here is Node's headless lifecycle host, not the full GUI
bundle. It runs the actual main-process registration and preload modules with
native ports supplied by the test, and executes selected renderer production
function declarations without evaluating the editor/preview UI dependencies.
No npm install is needed for this workflow. The original desktop packaging and
UI dependency graph are outside this export's supported runtime.
Run bash task_support/run.sh baseline for the existing behavior. Add lifecycle
coverage in test/transfer.test.cjs and run bash task_support/run.sh target.
