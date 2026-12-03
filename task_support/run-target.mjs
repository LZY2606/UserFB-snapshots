import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {spawnSync} from 'node:child_process';
const path='task_support/popup-session.test.mjs';
assert.ok(readFileSync(path,'utf8').trim(),'empty test file');
const r=spawnSync(process.execPath,['--import','./task_support/register.mjs','--test','--test-reporter=tap',path],{encoding:'utf8'});
process.stdout.write(r.stdout||'');process.stderr.write(r.stderr||'');
assert.equal(r.status,0,'tests failed');
const tests=Number(r.stdout.match(/^# tests (\d+)/m)?.[1]||0);
assert.ok(tests>=4,'at least four real test cases');
assert.ok(Number(r.stdout.match(/^# pass (\d+)/m)?.[1]||0)>=4,'at least four passed');assert.doesNotMatch(r.stdout,/^# skipped [1-9]/m);

assert.ok((r.stdout.match(/CONTRACT_ASSERTIONS_OK/g)||[]).length>=4,'four checked cases required');
