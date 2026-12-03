'use strict';
require('./load.cjs');
const fs=require('node:fs'),assert=require('node:assert/strict');
const {Wizard}=require('../src/core/wizard.ts');const fixture=require('./dom-fixture.cjs');
let active=null;const results=[];
const check=(value,message)=>{assert.ok(active,'check outside group');active.count++;assert.ok(value,message);};
const group=async(name,fn)=>{assert.ok(!active,'nested group');assert.ok(!results.some(x=>x.name===name),'duplicate group');active={name,count:0};try{await fn();assert.ok(active.count>0,'empty group');results.push(active);}finally{active=null;}};
async function main(){
 const mode=process.argv[2];let done=false;process.on('exit',()=>{if(!done)process.exitCode=1;});
 if(mode==='baseline')await group('baseline',()=>require('./baseline.cjs')({Wizard,fixture,check}));
 else if(mode==='target'){
  assert.ok(fs.existsSync(__dirname+'/branch.test.cjs'),'missing branch.test.cjs');const target=require('./branch.test.cjs');assert.equal(typeof target.run,'function','missing run');
  await target.run({Wizard,fixture,group,check});
  for(const name of ['routing','invalidation','draft'])assert.ok(results.some(x=>x.name===name&&x.count>0),'missing group '+name);
 }else throw Error('use baseline or target');
 done=true;console.log('CHECKS',JSON.stringify(results));
}
main().catch(e=>{console.error(e);process.exitCode=1;});
