import {spawnSync} from 'node:child_process';
import fs from 'node:fs';
const config=JSON.parse(fs.readFileSync(new URL('./target-config.json',import.meta.url)));
const p=spawnSync(process.execPath,[new URL('./run-cases.mjs',import.meta.url).pathname],{encoding:'utf8',timeout:30000});
process.stdout.write(p.stdout||''); process.stderr.write(p.stderr||'');
const lines=(p.stdout||'').trim().split('\n');
const complete=config.groups.every(g=>lines.some(s=>new RegExp('^PASS '+g+' assertions=[1-9][0-9]*$').test(s))) && lines.includes('SUITE_DONE '+config.groups.length);
if(p.error||p.status!==0||!complete){console.error('Target suite did not complete all assertion groups');process.exitCode=1;}
