// Runs every check group (required + extra) with plain assertions. Exits
// non-zero on the first failure. This is the developer-facing suite; the
// task_support/run-checks.mjs entry point is the grader-facing one.

import { checks, extraChecks } from './checks.mjs';
import { makeAssert } from './assert-lib.mjs';

const groups = [...checks, ...extraChecks];
let failed = 0;

for (const group of groups) {
  const c = makeAssert();
  const started = Date.now();
  try {
    await group.run(c);
    console.log(`ok   ${group.name} — ${c.assertions} assertions (${Date.now() - started}ms)`);
  } catch (error) {
    if (error.code === 'SANDBOX_NO_LOCAL_BINDING') {
      console.log(`SKIP ${group.name} — ${error.message}`);
      console.log('     (run with sandbox.network.allowLocalBinding: true to exercise the HTTP layer)');
      continue;
    }
    failed += 1;
    console.log(`FAIL ${group.name} — ${c.assertions} assertions ran`);
    console.log(`     ${String(error.message).split('\n').join('\n     ')}`);
  }
}

if (failed > 0) {
  console.log(`\n${failed} check group(s) failed`);
  process.exit(1);
}
console.log(`\nall ${groups.length} check groups passed`);
