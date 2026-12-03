'use strict';
const assert=require('node:assert/strict');
const fs=require('node:fs');
const path=require('node:path');
let active=null;const results=[];
exports.check=(value,message)=>{assert.ok(active,'check outside group');active.count++;assert.ok(value,message);};
exports.group=(name,fn)=>{assert.ok(!active,'nested group');assert.ok(!results.some(x=>x.name===name),'duplicate group');active={name,count:0};try{fn();assert.ok(active.count>0,'empty group '+name);results.push(active);}finally{active=null;}};
if(require.main===module){
 const mode=process.argv[2];
 if(mode==='baseline'){require('./baseline.cjs');}
 else if(mode==='target'){
  const file=path.join(__dirname,'preview.test.cjs');
  assert.ok(fs.existsSync(file),'missing preview.test.cjs');
  let done=false;
  process.on('exit',()=>{if(!done)process.exitCode=1;});
  require(file);
  for(const name of ['isolation','commit','lifecycle'])assert.ok(results.some(x=>x.name===name&&x.count>0),'missing nonempty group '+name);
  done=true;console.log('TARGET groups',JSON.stringify(results));
 }else throw Error('use baseline or target');
}
