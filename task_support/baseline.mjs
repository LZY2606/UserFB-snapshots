import assert from 'node:assert/strict';
const {produceWithPatches,applyPatches}=await import('../.task-build/immer.js');const {enablePatches}=await import('../.task-build/plugins/patches.js');enablePatches();const base={list:[1,2],label:'a'};const [next,patches,inverse]=produceWithPatches(base,d=>{d.list.push(3);d.label='b'});assert.deepEqual(next,{list:[1,2,3],label:'b'});assert.deepEqual(applyPatches(base,patches),next);assert.deepEqual(applyPatches(next,inverse),base);
console.log('PRODUCTION_BASELINE_OK');
