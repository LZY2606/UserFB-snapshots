'use strict';
const fs = require('node:fs');
const path = require('node:path');
const {spawnSync} = require('node:child_process');
const root = path.resolve(__dirname,'..');
const target = 'tests/relation-layout.test.mjs';
if (!fs.existsSync(path.join(root,target))) {
  console.error(`Missing target test: ${target}`); process.exit(2);
}
const run = spawnSync(process.execPath,['--require',path.join(__dirname,'assert-methods.cjs'),'--test','--test-reporter=tap',target],{cwd:root,encoding:'utf8',timeout:90000,maxBuffer:4*1024*1024});
const output = (run.stdout||'')+(run.stderr||'');
process.stdout.write(output);
if(run.error) console.error(run.error.message);
const stat = name => Number(output.match(new RegExp(`^# ${name} (\\d+)\\s*$`,'m'))?.[1]||0);
const calls = [...output.matchAll(/ASSERT_METHOD_CALLS=(\d+)/g)].reduce((n,m)=>n+Number(m[1]),0);
if(run.error || run.status!==0 || stat('tests')===0 || stat('pass')===0 || stat('fail')>0 || stat('skipped')>0 || stat('todo')>0 || calls===0) {
  console.error('Target requires executed tests and assert method calls, with no failures/skips/todos.');process.exit(1);
}
console.log('TARGET_CHECKS_OK');
