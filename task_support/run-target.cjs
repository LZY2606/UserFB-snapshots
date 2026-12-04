'use strict';
const assert=require('node:assert/strict');
const fs=require('node:fs');
const path=require('node:path');
const {spawnSync}=require('node:child_process');
if(process.argv[2]==='--child'){
 let count=0;
 const file=path.resolve('tests/scoped-overrides.cjs');
 if(!fs.statSync(file).isFile()||!fs.readFileSync(file,'utf8').trim())throw Error('missing or empty regression');
 const suite=require(file);assert.equal(typeof suite.run,'function');
 const check=(condition,message)=>{count++;assert.ok(condition,message)};
 Promise.resolve().then(()=>suite.run(check)).then(()=>{assert.ok(count>0,'no assertions');process.send({kind:'completed',count});}).catch(e=>{console.error(e);process.exitCode=1});
}else{
 const child=require('node:child_process').fork(__filename,['--child'],{stdio:['inherit','inherit','inherit','ipc']});
 let report;child.on('message',m=>{if(m.kind==='completed')report=m});
 const timeout=setTimeout(()=>{child.kill();process.exitCode=1},30000);
 child.on('exit',code=>{clearTimeout(timeout);if(code!==0||!report||report.count<1)process.exitCode=1;else console.log('SCOPED_OVERRIDES_OK assertions='+report.count)});
}
