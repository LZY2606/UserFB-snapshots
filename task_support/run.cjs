'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { browser } = require('./browser.cjs');
process.chdir(path.resolve(__dirname,'..'));
require('./build.cjs');
const timeout=setTimeout(()=>{console.error('contract runner timed out');process.exit(1);},45000);
(async()=>{
 const mode=process.argv[2] || 'target';
 assert(['baseline','target'].includes(mode),'unknown mode');
 if(mode==='baseline'){
   await require('./baseline.cjs')();
   console.log(await browser('task_support/baseline.html','BROWSER_BASELINE_OK'));
 }else{
   assert(fs.existsSync('examples/async-quote.html'),'missing examples/async-quote.html');
   assert(fs.existsSync('test/async-computed.test.cjs'),'missing test/async-computed.test.cjs');
   const ko=require('./../.task-build/knockout.cjs');
   await require('./consumer.cjs')(ko);
   const cases=require(path.resolve('test/async-computed.test.cjs'));
   for(const name of ['tracking','settlement','lifecycle','browser']){
     assert.equal(typeof cases[name],'function','missing group '+name);
     let count=0;
     const check={};
     for(const method of ['ok','equal','notEqual','deepEqual','strictEqual','throws','rejects','match']){
       check[method]=(...args)=>{count++;return assert[method](...args);};
     }
     let browserRuns=0;
     await cases[name](check,{ko,browser:async(...args)=>{
       const result=await browser(...args);browserRuns++;return result;
     }});
     assert(count>0,'no assertions in '+name);
     if(name==='browser')assert(browserRuns>0,'browser group did not run a browser page');
     console.log('ASYNC_ASSERTIONS '+name+'='+count);
   }
   console.log('TARGET_OK');
 }
})().catch(error=>{console.error(error.stack);process.exitCode=1;}).finally(()=>clearTimeout(timeout));
