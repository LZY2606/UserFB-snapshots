Run the existing production baseline with `node --test task_support/baseline.test.cjs`.
The offline DOM host uses the vendored jsdom. It implements DOM events and focus, but has
no layout engine or native wheel/scroll implementation. scrollTo requests are recorded only.

Add task_support/contracts.mjs with a default async function receiving
{assert, check, createWindow, load}. createWindow(html) creates a fresh DOM window;
load(window) evaluates the actual source closure and returns the component API.
Use `await check('GROUP', async assert => { ... })` for every group below, with at
least one real assert from node:assert/strict in each. Close each DOM window afterwards.
Groups: branch, draft, resource, dismiss, errors. Run `node task_support/run-target.cjs`.
The runner rejects missing modules, missing/empty groups, failed assertions, early exit,
and test functions that never finish. It checks execution, not test quality or coverage.
