const fs = require('node:fs');
const path = require('node:path');
const {spawnSync} = require('node:child_process');
const root = path.resolve(__dirname, '..');
const target = path.join(root, 'test/focus-bridge.test.cjs');
if (!fs.existsSync(target)) { console.error('Missing test/focus-bridge.test.cjs'); process.exit(1); }
const base = spawnSync(process.execPath, ['task_support/baseline.cjs'], {cwd:root, encoding:'utf8', timeout:30000});
process.stdout.write(base.stdout || ''); process.stderr.write(base.stderr || '');
if (base.status !== 0) process.exit(1);
const run = spawnSync(process.execPath, ['--require', './task_support/assert-meter.cjs', '--test', '--test-reporter=tap', 'test/focus-bridge.test.cjs'], {cwd:root, encoding:'utf8', timeout:30000});
const output = (run.stdout || '') + (run.stderr || ''); process.stdout.write(output);
const count = +(output.match(/# tests (\d+)/)?.[1] || 0);
const assertions = +(output.match(/ASSERT_METHOD_CALLS=(\d+)/)?.[1] || 0);
if (run.status !== 0 || !count || !assertions || !/# fail 0\b/.test(output) || !/# skipped 0\b/.test(output)) process.exit(1);
console.log('TARGET_TESTS_OK tests=' + count + ' assertions=' + assertions);
