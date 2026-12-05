import {spawnSync} from 'node:child_process';
import {existsSync} from 'node:fs';
const target = 'tests/constraint-group.test.mjs';
if(!existsSync(target))throw new Error('Missing '+target);
const r=spawnSync(process.execPath,['--no-warnings','--experimental-loader','./task_support/loader.mjs','./task_support/target-driver.mjs',target],{encoding:'utf8',timeout:60000});
process.stdout.write(r.stdout||'');process.stderr.write(r.stderr||'');if(r.error)throw r.error;
if(!/^TARGET_OK [1-9][0-9]* [1-9][0-9]*$/m.test(r.stdout||''))process.exit(1);
process.exit(r.status===null?1:r.status);
