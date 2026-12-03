# Localized interactive content

This workspace contains the Fluent DOM production source closure and a small Node runner. All runtime dependencies are included. Use Node 20 or newer with VM modules available.

- `bash task_support/run.sh baseline` runs the original overlay and batch translation paths.
- `bash task_support/run.sh target` loads `task_support/overlay_cases.mjs`. Export `async run({translateElement, DOMLocalization, createDocument, check, group})`. Groups are `scopes`, `ownership`, and `integration`; each must perform at least six comparisons using `check(actual, expected, message)`.

`createDocument(html)` uses the bundled Domino HTML parser and DOM tree/event implementation. It provides no layout, focus or paint model. Empty `querySelector` results may be nullish; use boolean checks for existence. The production modules are loaded directly from `fluent-dom/src`, without a generated distribution or build cache. The target file is intentionally absent until new cases are added.

Fluent DOM and cached-iterable use Apache-2.0; see LICENSE and NOTICE. Domino uses BSD-2-Clause; see node_modules/domino/LICENSE. Vendored package versions and public sources are listed in THIRD_PARTY.md.
