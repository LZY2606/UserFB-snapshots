Wizard-JS source export. The upstream MIT license is in LICENSE.

Use Node.js 24 or later. No package installation is needed. The source loader
uses Node's type erasure API on the original TypeScript modules. Production
changes belong in src/core, rather than in a prebuilt distribution bundle.

`node task_support/run.cjs baseline` runs the original wizard navigation and
required-field behavior with a small DOM fixture. The fixture models only the
DOM operations used by the component; it does not implement browser layout or
all native HTML constraint rules.

`node task_support/run.cjs target` loads the future branch.test.cjs. Export an
async run({Wizard,fixture,group,check}) function, await each group, and call
check(condition,message) inside routing, invalidation and draft. Empty groups,
missing files and an early process.exit(0) fail the runner.

`node task_support/serve.cjs` serves the original linear example locally.
The server erases source types and serves the included CSS without a CDN.
Add the branching demonstration at demo/branching.html.
