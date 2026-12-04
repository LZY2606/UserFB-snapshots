// Runs the Go tests, the browser-controller demo checks and the three protocol
// groups. Used locally; the graded entry point remains task_support/run-checks.mjs.
import {spawnSync} from 'node:child_process';
import assert from 'node:assert/strict';
import {checks} from './checks.mjs';
import * as browserDemo from './browser-demo.mjs';

const go = spawnSync('go', ['test', './...'], {
  encoding: 'utf8',
  env: {...process.env, GOCACHE: process.cwd() + '/.gocache', GOTELEMETRY: 'off'},
});
process.stdout.write(go.stdout || '');
process.stderr.write(go.stderr || '');
assert.equal(go.status, 0, 'Go tests failed');

function counter() {
  const counts = {assertions: 0};
  const c = {
    equal(a, b, msg) { assert.deepEqual(a, b, msg); counts.assertions++; },
    ok(v, msg) { assert.ok(v, msg); counts.assertions++; },
    deepEqual(a, b, msg) { assert.deepEqual(a, b, msg); counts.assertions++; },
  };
  return {c, counts};
}

const totals = [];
for (const group of checks) {
  const {c, counts} = counter();
  await group.run(c);
  if (counts.assertions === 0) throw new Error('no assertions in ' + group.name);
  totals.push({name: group.name, assertions: counts.assertions});
}
const {c, counts} = counter();
await browserDemo.run(c);
await browserDemo.runBrowserDemo(c);
totals.push({name: 'browser-demo', assertions: counts.assertions});
console.log(JSON.stringify(totals));
console.log('ALL_CHECKS_OK');
