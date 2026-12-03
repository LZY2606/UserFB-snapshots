const {spawnSync}=require('node:child_process');
const fs=require('node:fs');
const path=require('node:path');
const assert=require('node:assert/strict');
const root=path.resolve(__dirname,'..');
function run(file,args=[]){
 const p=spawnSync(process.execPath,[file,...args],{cwd:root,encoding:'utf8',timeout:120000});
 process.stdout.write(p.stdout||'');process.stderr.write(p.stderr||'');
 assert.ok(!p.error&&p.status===0,`${file} did not finish successfully`);return p.stdout||'';
}
try{
 for(const required of ['test/iterative-calculation.cjs','examples/iterative-calculation.cjs']) assert.ok(fs.existsSync(path.join(root,required))&&fs.statSync(path.join(root,required)).size>0,`Missing or empty ${required}`);
 run('task_support/build.cjs');
 const base=run('task_support/baseline.cjs');assert.match(base,/BASELINE_OK assertions=22/);
 const out=run('task_support/run-cases.cjs');
 for(const g of ['rounds','ranges','edits','failure'])assert.match(out,new RegExp(`^PASS ${g} assertions=[1-9][0-9]*$`,'m'));
 assert.ok(out.trim().endsWith('SUITE_DONE 4'),'Suite exited before completion');
 const {HyperFormula}=require(path.join(root,'.task-build/index.js'));
 const first=HyperFormula.buildFromArray([['=(B1+1)/2','=(A1+1)/2']],{licenseKey:'gpl-v3',iterativeCalculation:true,iterationLimit:1,iterationTolerance:0.6});
 try{for(const col of [0,1])assert.equal(first.getCellValue({sheet:0,col,row:0}),0.5,'Public simultaneous first-round example');}finally{first.destroy();}

 const output=path.join(root,'.task-output');fs.rmSync(output,{recursive:true,force:true});fs.mkdirSync(output);
 const log=run('examples/iterative-calculation.cjs',[output]);assert.match(log,/EXAMPLE_DONE/);
 const result=JSON.parse(fs.readFileSync(path.join(output,'iteration.json'),'utf8'));
 for(const name of ['before','after']){
  assert.ok(Array.isArray(result[name])&&result[name].length>=2,'Example must read workbook values');
  assert.ok(result[name].every(Number.isFinite),'Example values must be finite');
  const expected=name==='before'?[4/3,5/3]:[2,2];
  assert.ok(expected.every((value,index)=>Math.abs(result[name][index]-value)<=1e-6),'Public SUM feedback example values differ');
 }
 console.log('TARGET_OK groups=4 example=iteration.json');
}catch(e){console.error(e);process.exitCode=1;}
