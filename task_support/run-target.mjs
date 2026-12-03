import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {spawnSync} from 'node:child_process';
const child=(args)=>{
 const result=spawnSync(process.execPath,args,{encoding:'utf8',timeout:30000});
 process.stdout.write(result.stdout||'');process.stderr.write(result.stderr||'');
 assert.equal(result.status,0,'child process must succeed');return result.stdout;
};
child(['task_support/baseline.mjs']);
const target='task_support/attachment-versions.test.mjs';
assert.ok(readFileSync(target,'utf8').trim(),'empty test file');
const out=child(['--import','./task_support/register.mjs','--test','--test-reporter=tap',target]);
assert.ok(Number(out.match(/^# tests (\d+)/m)?.[1]||0)>=4,'four test cases required');
assert.ok(Number(out.match(/^# pass (\d+)/m)?.[1]||0)>=4,'four passed tests required');
assert.doesNotMatch(out,/^# (?:skipped|cancelled) [1-9]/m);
assert.ok((out.match(/CONTRACT_ASSERTIONS_OK/g)||[]).length>=4,'four checked cases required');
