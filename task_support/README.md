Run `node task_support/run.cjs baseline` from the source root. Node and the included TypeScript compiler suffice; no install is required. Build output goes to `.task-build`; the browser entry is `.task-build/browser/timeline.js` and exposes `timelineModule`. Source is compiled for every run; transpilation does not perform type checking.

The future `target` command requires tests/segments.target.cjs to register ripple, snap, history and interaction groups with group/check from check.cjs. Each group needs at least three successful assertions. The runner then calls the public segment API against fixed numeric expectations and requires examples/segments.html to reference the browser component. This scaffolding supplies no segment implementation. The ordinary baseline remains available.

TypeScript 5.5.3 is vendored from its published npm package; its license is vendor/typescript.LICENSE.txt. The original component is covered by ../LICENSE.
