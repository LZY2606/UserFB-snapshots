import {spawnSync} from 'node:child_process';
import {existsSync} from 'node:fs';
const file='tools/chapter-edit.test.mjs';
if(!existsSync(file))throw Error(`missing ${file}`);
const p=spawnSync(process.execPath,['--test','--test-reporter=tap',file],{encoding:'utf8',timeout:120000});
process.stdout.write(p.stdout||'');process.stderr.write(p.stderr||'');
if(p.status!==0||p.error)throw Error('target tests failed');
if(!/^# tests [1-9][0-9]*$/m.test(p.stdout)||!/^# fail 0$/m.test(p.stdout)||!/^# skipped 0$/m.test(p.stdout)||/\b(?:SKIP|TODO)\b/.test(p.stdout))throw Error('empty or skipped target tests');
for(const name of ['partition','origin-links','commit-reopen','reader-paths']){
  if(!new RegExp(`^ok \\d+ - ${name}$`,'m').test(p.stdout))throw Error(`missing passing group ${name}`);
}
