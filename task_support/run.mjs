import fs from 'node:fs';import path from 'node:path';import cp from 'node:child_process';import {fileURLToPath} from 'node:url';import assert from 'node:assert/strict';
const root=fileURLToPath(new URL('..',import.meta.url));process.chdir(root);
const mode=process.argv[2]??'baseline';assert(['baseline','target'].includes(mode));
function run(file,args=[],log=false){
 const p=cp.spawnSync(process.execPath,[file,...args],{cwd:root,encoding:'utf8',timeout:180000,maxBuffer:4*1024*1024});
 process.stdout.write(p.stdout??'');process.stderr.write(p.stderr??'');
 if(p.error||p.status!==0){console.error(`ENTRY_FAILED ${file} exit=${p.status} signal=${p.signal}`);process.exit(p.status>0?p.status:1);}
 return p.stdout;
}
if(mode==='target'){
 for(const p of ['src/clips/CompositionClip.js','src/preview/CompositionEvaluator.js','tests/composition_target.mjs','examples/nested_composition.mjs']){
  assert(fs.existsSync(p)&&fs.statSync(p).isFile()&&fs.readFileSync(p,'utf8').trim().length>0,`REQUIRED_NONEMPTY ${p}`);
 }
 // Mandatory production modules are parsed and evaluated even if a new test merely counts assertions.
 await import('../src/clips/CompositionClip.js');await import('../src/preview/CompositionEvaluator.js');
 run('task_support/api.mjs');
 const output=run('task_support/run-tests.mjs');
 for(const name of ['instances','isolation','async_snapshot'])assert(new RegExp(`^GROUP ${name} checks=[1-9][0-9]* COMPLETE$`,'m').test(output),`INCOMPLETE_GROUP ${name}`);
 assert(/^TARGET_COMPLETE groups=3$/m.test(output),'INCOMPLETE_TARGET');
 fs.mkdirSync('.task-out',{recursive:true});const out=path.resolve('.task-out/nested.rgba');
 fs.rmSync(out,{force:true});run('examples/nested_composition.mjs',[out]);
 const pixels=fs.readFileSync(out);assert(pixels.length>=4&&pixels.length%4===0&&pixels.some((v,i)=>i%4===3&&v!==0),'EXAMPLE_FRESH_VISIBLE_RGBA');
 console.log(`EXAMPLE_FRESH_VISIBLE_RGBA bytes=${pixels.length}`);
}
run('task_support/baseline.mjs');
