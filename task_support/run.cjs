const fs=require('node:fs');const path=require('node:path');const cp=require('node:child_process');
const root=path.join(__dirname,'..');const mode=process.argv[2]||'baseline';
const groups=['versions','upgrade','history'];
if(mode==='worker') {
 (async()=>{
  const target=path.join(root,'test','subflow-versions.cjs');
  if(!fs.existsSync(target)||fs.statSync(target).size===0)throw new Error('missing target file');
  const cases=require(target);if(!Array.isArray(cases)||cases.length===0)throw new Error('empty target suite');
  const counts=Object.fromEntries(groups.map(g=>[g,0]));
  const base=require('node:assert/strict');const load=require('./load.cjs');
  for(const entry of cases){
   if(!entry||!groups.includes(entry.group)||typeof entry.name!=='string'||!entry.name||typeof entry.run!=='function')throw new Error('invalid case');
   let checks=0;
   const assert=new Proxy(base,{apply(fn,self,args){checks++;return Reflect.apply(fn,self,args);},get(fn,key){const value=fn[key];return typeof value==='function'?function(...args){checks++;return Reflect.apply(value,fn,args);}:value;}});
   await entry.run({assert,load});if(checks===0)throw new Error('case has no content assertions: '+entry.name);
   counts[entry.group]+=checks;
  }
  for(const g of groups){if(counts[g]===0)throw new Error('missing group '+g);console.log('TASK_GROUP_DONE '+g+' checks='+counts[g]);}
  console.log('TASK_TARGET_DONE');
 })().catch(err=>{console.error(err);process.exitCode=1;});
} else if(mode==='baseline') {
 require('./baseline.cjs')();
} else if(mode==='target') {
 require('./baseline.cjs')();
 const result=cp.spawnSync(process.execPath,[__filename,'worker'],{cwd:root,encoding:'utf8',timeout:90000});
 process.stdout.write(result.stdout||'');process.stderr.write(result.stderr||'');
 if(result.error)console.error(result.error);
 const text=result.stdout||'';
 if(result.status!==0||!/^TASK_TARGET_DONE$/m.test(text)||groups.some(g=>!new RegExp('^TASK_GROUP_DONE '+g+' checks=[1-9][0-9]*$','m').test(text)))process.exitCode=1;
} else {throw new Error('expected baseline or target');}
