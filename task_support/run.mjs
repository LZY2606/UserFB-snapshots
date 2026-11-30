import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {fileURLToPath} from 'node:url';
const root=fileURLToPath(new URL('../',import.meta.url));process.chdir(root);
const cfg=JSON.parse(fs.readFileSync('task_support/config.json','utf8'));
const nonempty=p=>assert.ok(fs.statSync(p).isFile()&&fs.statSync(p).size>0,`REQUIRED_NONEMPTY ${p}`);
function run(file,args=[]){const r=spawnSync(process.execPath,[...process.execArgv,file,...args],{cwd:root,encoding:'utf8',timeout:120000,maxBuffer:8*1024*1024});process.stdout.write(r.stdout||'');process.stderr.write(r.stderr||'');assert.equal(r.error,undefined,`CHILD_ERROR ${file}`);assert.equal(r.status,0,`CHILD_FAILED ${file}`);return r.stdout;}
const mode=process.argv[2]||'baseline';
if(mode==='baseline'){assert.match(run('task_support/baseline.mjs'),/BASELINE_OK/);}
else if(mode==='target'){
 for(const p of [cfg.target,cfg.example,...cfg.production])nonempty(p);
 assert.match(run('task_support/api-consumer.mjs'),/API_CONSUMER_OK/);
 const output=run('task_support/cases.mjs');
 for(const g of cfg.groups)assert.match(output,new RegExp(`^GROUP ${g} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$`,'m'));
 assert.match(output,/^TARGET_COMPLETE cases=[1-9][0-9]*$/m);
 const dir=fs.mkdtempSync(path.join(os.tmpdir(),'shadow-example-'));
 try{
  run(cfg.example,[dir]);const artifact=path.join(dir,cfg.artifact);nonempty(artifact);
  const data=JSON.parse(fs.readFileSync(artifact,'utf8'));
  const finite=(n)=>assert.ok(typeof n==='number'&&Number.isFinite(n),'EXAMPLE_FINITE');
  if(cfg.kind==='atlas'){
   assert.ok(Array.isArray(data.frames)&&data.frames.length>=3);
   let rejected=false,allocated=false;
   for(const f of data.frames){
    assert.ok(Array.isArray(f.allocations)&&Array.isArray(f.rejected)&&Array.isArray(f.moved));
    rejected ||= f.rejected.length>0;allocated ||= f.allocations.length>0;
    for(const a of f.allocations){finite(a.id);assert.ok(Array.isArray(a.faces)&&[1,6].includes(a.faces.length));for(const r of a.faces){assert.equal(r.length,3);r.forEach(finite);assert.ok(r[0]>=0&&r[1]>=0&&r[2]>=16);}}
    f.rejected.forEach(finite);f.moved.forEach(finite);
   }
   assert.ok(rejected&&allocated);
  }else{
   assert.ok(Array.isArray(data.samples)&&data.samples.length>=3);
   assert.ok(new Set(data.samples.map(s=>JSON.stringify(s.point))).size>=3,'DISTINCT_EXAMPLE_POINTS');
   for(const s of data.samples){for(const key of ['point','direction','color']){assert.equal(s[key].length,3);s[key].forEach(finite);}assert.ok(Array.isArray(s.weights)&&s.weights.length>0);s.weights.forEach(finite);assert.ok(s.weights.every(v=>v>=0)&&Math.abs(s.weights.reduce((a,b)=>a+b,0)-1)<1e-6);}
  }
  console.log('EXAMPLE_COMPLETE');
 }finally{fs.rmSync(dir,{recursive:true,force:true});}
 assert.match(run('task_support/baseline.mjs'),/BASELINE_OK/);console.log('TARGET_ALL_COMPLETE');
}else throw new Error('expected baseline or target');
