Wizard-JS source export. The upstream MIT license is in LICENSE.

Use Node.js 24 or later. No package installation is needed. The source loader
uses Node's type erasure API on the original TypeScript modules. Production
changes belong in src/core, rather than in a prebuilt distribution bundle.

`node task_support/run.cjs baseline` runs the original wizard navigation and
required-field behavior with a small DOM fixture. The fixture models only the
DOM operations used by the component; it does not implement browser layout or
all native HTML constraint rules.

`node task_support/run.cjs target` loads `branch.test.cjs`, which exports an
async run({Wizard,fixture,group,check}) function and exercises the branching
mode (`branching:{start,steps}`) through three groups — `routing`,
`invalidation` and `draft` — with 190+ real DOM/Event assertions covering
button and nav events, value retention and submit projection, same-name
fields, dependency/path invalidation, atomic configuration and draft
rejection, and two independent wizards. Empty groups, missing files and an
early process.exit(0) fail the runner.

`node task_support/serve.cjs` serves the examples locally
(`http://127.0.0.1:8080/demo/linear.html` and
`http://127.0.0.1:8080/demo/branching.html`).
The server erases source types and serves the included CSS without a CDN.
The branching demo is a personal-vs-organisation application with a shared
review step, draft export/import and DOM reorder controls.
