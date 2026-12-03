'use strict';
const assert=require('node:assert/strict'),load=require('./load.cjs');
const {Hammer,window,pointer}=load();
const inner=window.document.getElementById('inner'),outer=window.document.getElementById('outer'),events=[];
function pan(el,name){
 const m=new Hammer.Manager(el,{inputClass:Hammer.PointerEventInput,recognizers:[]});m.add(new Hammer.Pan({threshold:0}));
 m.on('panstart panend pancancel',e=>events.push([name,e.type,e.deltaX]));return m;
}
const a=pan(inner,'inner'),b=pan(outer,'outer');assert.equal(typeof Hammer.PointerArena,'undefined');
pointer(inner,'pointerdown',1,0);assert.equal(a.input.store.length,1);assert.equal(b.input.store.length,1);
pointer(window,'pointermove',1,20);assert.equal(events.filter(x=>x[1]==='panstart').length,2);assert.equal(events[0][2],20);
pointer(inner,'lostpointercapture',1,20);assert.equal(a.input.store.length,1);assert.equal(events.filter(x=>x[1]==='pancancel').length,0);
pointer(window,'pointerup',1,20);assert.equal(events.filter(x=>x[1]==='panend').length,2);assert.equal(a.input.store.length,0);assert.equal(b.input.store.length,0);a.destroy();b.destroy();
const p=new Hammer.Manager(outer,{inputClass:Hammer.PointerEventInput,recognizers:[]});p.add(new Hammer.Pinch({threshold:0}));
let scale=0;p.on('pinch',e=>{scale=e.scale;});
pointer(outer,'pointerdown',2,0);pointer(outer,'pointerdown',3,100);pointer(window,'pointermove',3,200);assert.equal(scale,2);
pointer(window,'pointerup',2,0);pointer(window,'pointerup',3,200);p.destroy();
console.log('PASS baseline: nested managers both pan deltaX=20; lost ignored; pinch scale=2');
