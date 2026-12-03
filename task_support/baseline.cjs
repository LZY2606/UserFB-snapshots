'use strict';
const assert=require('node:assert/strict'),load=require('./load.cjs');
(async()=>{
 const {keyboard:k,event}=await load();const calls=[];
 k.bind('ctrl+s',e=>calls.push(['global','press',e.keyCode]),e=>calls.push(['global','release',e.keyCode]));
 k.withContext('panel',()=>k.bind('ctrl+s',e=>calls.push(['panel','press',e.keyCode]),e=>calls.push(['panel','release',e.keyCode])));
 k.setContext('panel');event('keydown',17);event('keydown',83);
 assert.equal(calls.filter(x=>x[1]==='press').length,2);assert.equal(calls[0][0],'panel');assert.equal(calls[1][0],'global');
 k.setContext('global');assert.equal(calls.filter(x=>x[1]==='release').length,2);assert.equal(calls[2][2],undefined);
 assert.equal(k._locale.pressedKeys.length,0);k.stop();
 const {keyboard:j,event:send}=await load();let n=0;j.bind('a',()=>n++);
 send('compositionstart',0);send('keydown',65,{isComposing:true});assert.equal(n,1);send('keyup',65);send('compositionend',0);
 let macro=0;j.bind('!',()=>macro++);send('keydown',16);send('keydown',49);assert.equal(macro,1);send('keyup',49);send('keyup',16);j.stop();
 console.log('PASS baseline: panel+global both press; context emits 2 synthetic releases; composing a triggers; shift+1 macro=1');
})().catch(e=>{console.error(e);process.exitCode=1;});
