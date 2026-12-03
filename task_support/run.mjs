import {spawnSync} from 'node:child_process';
import {fileURLToPath} from 'node:url';
const mode=process.argv[2];
if(!['baseline','target'].includes(mode)) throw new Error('use baseline or target');
const root=fileURLToPath(new URL('../',import.meta.url));
const child=spawnSync(process.execPath,['--import','./task_support/register.mjs','./task_support/worker.mjs',mode],{cwd:root,encoding:'utf8',env:{...process.env,TZ:'America/New_York'},timeout:90000,maxBuffer:4*1024*1024});
process.stdout.write(child.stdout||'');process.stderr.write(child.stderr||'');
if(child.error||child.status!==0) process.exit(1);
if(mode==='target') {
  for(const group of ['publication','measurement_anchor','collapse_lifecycle'])
    if(!new RegExp(`^TASK_GROUP_OK ${group} [1-9][0-9]*$`,'m').test(child.stdout)) throw new Error(`unfinished group ${group}`);
  if(!child.stdout.includes('\nTASK_CONTRACT_OK\n')) throw new Error('unfinished target');
}
