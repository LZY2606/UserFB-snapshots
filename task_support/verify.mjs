import {spawnSync} from 'node:child_process';
const args = ["--no-warnings", "--loader", "./task_support/source-loader.mjs", "task_support/run-target.mjs"];
const run=spawnSync(process.execPath,args,{cwd:new URL('..',import.meta.url),encoding:'utf8'});
process.stdout.write(run.stdout??'');process.stderr.write(run.stderr??'');
if(run.status!==0 || !/^TARGET_OK groups=3 assertions=[1-9][0-9]*$/m.test(run.stdout??'')) process.exit(1);
