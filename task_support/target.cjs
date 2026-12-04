const {spawnSync} = require('node:child_process');
const {existsSync} = require('node:fs');
const testFile = 'test/row-drafts.test.mjs';
if (!existsSync(testFile)) {console.error('Missing test file:', testFile); process.exit(2);}
const run = spawnSync(process.execPath, ['--loader','./task_support/loader.mjs','--require','./task_support/assertions.cjs','--test','--test-reporter=tap',testFile], {encoding:'utf8',env:{...process.env,TZ:'America/New_York'}});
const output=(run.stdout||'')+(run.stderr||'');process.stdout.write(output);
const tests = Number(output.match(/^# tests (\d+)$/m)?.[1] || 0);
const passed = Number(output.match(/^# pass (\d+)$/m)?.[1] || 0);
const assertions = [...output.matchAll(/TASK_ASSERTIONS (\d+)/g)].reduce((n,m)=>n+Number(m[1]),0);
if (run.status!==0 || tests<1 || passed<1 || assertions<1 || !/^1\.\.[1-9]\d*$/m.test(output)) process.exit(run.status || 3);
console.log(`TARGET_OK tests=${tests} assertions=${assertions}`);
