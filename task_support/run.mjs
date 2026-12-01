import fs from 'node:fs';
import path from 'node:path';
import os from 'node:os';
import { fileURLToPath } from 'node:url';
import { spawnSync } from 'node:child_process';
import assert from 'node:assert/strict';
process.chdir(fileURLToPath(new URL('..',import.meta.url)));
const mode=process.argv[2]??'baseline';
function execute(file,args=[]){
 const result=spawnSync(process.execPath,[file,...args],{encoding:'utf8',timeout:240000});
 process.stdout.write(result.stdout??''); process.stderr.write(result.stderr??'');
 if(result.error)throw result.error;
 assert.equal(result.signal,null,'child signal');
 assert.equal(result.status,0,`${file} failed`);
 return result.stdout;
}
if(mode==='baseline') { execute('task_support/baseline.mjs'); }
else {
 assert.equal(mode,'target');
 for(const file of ['src/scene/shared-skin-pose.js','test/scene/shared-skin.target.mjs','examples/shared-skin.mjs'])
  assert.ok(fs.statSync(file).isFile()&&fs.statSync(file).size>0,`missing/empty ${file}`);
 const entry=execute('task_support/entry.mjs');
 assert.match(entry,/^SHARED_SKIN_PRODUCTION_ENTRY_OK world_x=2$/m);
 const out=fs.mkdtempSync(path.join(os.tmpdir(),'shared-skin-'));
 execute('examples/shared-skin.mjs',[out]);
 const output=path.join(out,'poses.json');
 assert.ok(fs.statSync(output).size>0,'example produced no fresh file');
 const poses=JSON.parse(fs.readFileSync(output,'utf8'));
 assert.ok(Array.isArray(poses.frames)&&poses.frames.length>=2);
 for(const frame of poses.frames){
  assert.ok(Number.isFinite(frame.time));
  assert.ok(Array.isArray(frame.draws)&&frame.draws.length>=2);
  for(const draw of frame.draws){assert.ok(Array.isArray(draw.positions)&&draw.positions.length>=3&&draw.positions.length%3===0);assert.ok(draw.positions.every(Number.isFinite));}
 }
 const stdout=execute('task_support/driver.mjs');
 for(const group of ['publication','shader','ownership'])assert.match(stdout,new RegExp(`^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$`,'m'));
 assert.match(stdout,/^TARGET_COMPLETE cases=[1-9][0-9]*$/m);
 execute('task_support/normal.mjs');
 console.log('SHARED_SKIN_TARGET_COMPLETE');
}
