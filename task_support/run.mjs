import { spawnSync } from 'node:child_process';
import { existsSync, statSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { dirname, resolve } from 'node:path';
process.chdir(resolve(dirname(fileURLToPath(import.meta.url)),'..'));
const mode=process.argv[2]??'baseline';
if(!['baseline','target'].includes(mode))throw new Error('Expected baseline or target');
function run(file,target){
 if(!existsSync(file)||statSync(file).size===0)throw new Error('Missing nonempty '+file);
 const r=spawnSync(process.execPath,['--test','--test-reporter=tap',file],{encoding:'utf8'});
 process.stdout.write(r.stdout??'');process.stderr.write(r.stderr??'');
 if(r.error||r.status!==0)process.exit(r.status||1);
 const out=r.stdout??'';
 if(!/^# tests [1-9][0-9]*$/m.test(out)||!/^# pass [1-9][0-9]*$/m.test(out))throw new Error('No executed tests');
 if(target&&!/^# CONTRACT_COMPLETE groups=3 checks=[1-9][0-9]*$/m.test(out))throw new Error('Contracts did not execute all groups with assertions');
}
if(mode==='target')run('task_support/contracts.test.mjs',true);
run('task_support/baseline.test.mjs',false);
console.log(mode==='baseline'?'BASELINE_COMPLETE tests=4':'TARGET_AND_BASELINE_COMPLETE');
