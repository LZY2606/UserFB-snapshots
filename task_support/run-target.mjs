import { fork } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { access } from 'node:fs/promises';
import assert from 'node:assert/strict';

if (process.argv[2] === '--worker') {
  const bridge = await import('../src/handoff.js');
  assert.equal(typeof bridge.createBoundaryHandoff, 'function');
  await import('../test/handoff.test.mjs');
  const { run } = await import('./check.mjs');
  const results = await run();
  await access(new URL('../examples/handoff.mjs', import.meta.url));
  await import('../examples/handoff.mjs');
  process.send({ complete: true, results });
} else {
  const child = fork(fileURLToPath(import.meta.url), ['--worker'], { stdio: ['inherit', 'inherit', 'inherit', 'ipc'] });
  let report;
  child.on('message', message => { report = message; });
  const timer = setTimeout(() => { child.kill(); }, 30000);
  const code = await new Promise((resolve, reject) => { child.on('error', reject); child.on('exit', resolve); });
  clearTimeout(timer);
  assert.equal(code, 0, 'Target process failed or timed out');
  assert.equal(report?.complete, true, 'Target process exited before completing scenarios and example');
  assert.equal(report.results.length, 5);
  assert.ok(report.results.every(item => item.assertions > 0));
  console.log('HANDOFF_TARGET_COMPLETE scenarios=5');
}
