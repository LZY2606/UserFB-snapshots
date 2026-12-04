Run `node task_support/baseline.mjs` for existing production behavior.
Run `node task_support/run.mjs` for the added feature after implementation.
The host uses the bundled jsdom, no dependency installation. It does not provide layout or native keyboard editing.
The target exports cases as {name,run}; run({check,createHost}) must perform at least two checks. Close every host after use.
