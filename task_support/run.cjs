'use strict';
const fs=require('node:fs');
const path=require('node:path');
const {spawnSync}=require('node:child_process');
const mode=process.argv[2]||'baseline';
if (!['baseline','target'].includes(mode)) throw new Error('mode must be baseline or target');
if (!process.argv.includes('--child')) {
  const r=spawnSync(process.execPath,[__filename,mode,'--child'],{encoding:'utf8'});
  process.stdout.write(r.stdout||'');process.stderr.write(r.stderr||'');
  if (r.error) throw r.error;
  if (r.status!==0) process.exit(r.status||1);
  if (!/^NORMAL graph nested_value=7 restored_value=7$/m.test(r.stdout)) throw new Error('normal baseline incomplete');
  if (mode==='target') {
    for(const g of ['boundary','rewire','canvas']) if(!new RegExp('^GROUP '+g+' cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$','m').test(r.stdout)) throw new Error('missing group '+g);
    if(!/^TARGET_COMPLETE cases=[1-9][0-9]*$/m.test(r.stdout)) throw new Error('target incomplete');
  } else if(!/^SOURCE_GAP /m.test(r.stdout)) throw new Error('starting point incomplete');
} else (async()=>{
  require('./baseline.cjs')(mode==='baseline');
  if(mode!=='target')return;
  const target=path.join(__dirname,'..','test','port-reconnect.cjs');
  if(!fs.existsSync(target)||!fs.statSync(target).size)throw new Error('missing target tests');
  const cases=require(target),groups=['boundary','rewire','canvas'];
  if(!Array.isArray(cases)||!cases.length)throw new Error('empty target cases');
  if(cases.some(c=>!c||!groups.includes(c.group)||typeof c.name!=='string'||!c.name.trim()||typeof c.run!=='function'))throw new Error('invalid case');
  const strict=require('node:assert/strict');
  for(const group of groups){let ran=0,checks=0;
    for(const c of cases.filter(c=>c.group===group)){
      let count=0;
      const assert=new Proxy(strict,{apply(t,self,args){count++;return Reflect.apply(t,self,args);},get(t,k){const v=t[k];return typeof v==='function'?(...args)=>{count++;return Reflect.apply(v,t,args);}:v;}});
      await c.run({assert,load:require('./load.cjs')});
      if(!count)throw new Error('no assertions: '+c.name);
      ran++;checks+=count;
    }
    if(!ran||!checks)throw new Error('empty group '+group);
    console.log(`GROUP ${group} cases=${ran} checks=${checks} COMPLETE`);
  }
  console.log(`TARGET_COMPLETE cases=${cases.length}`);
})().catch(e=>{console.error(e);process.exitCode=1;});
