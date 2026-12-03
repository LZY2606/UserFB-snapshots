import assert from 'node:assert/strict';
const {computePosition}=await import('../packages/core/src/computePosition.ts');const r=await computePosition({}, {}, {placement:'bottom',platform:{getElementRects:async()=>({reference:{x:10,y:20,width:40,height:10},floating:{x:0,y:0,width:20,height:8}}),isRTL:async()=>false}});assert.equal(r.x,20);assert.equal(r.y,30);assert.equal(r.placement,'bottom');
console.log('PRODUCTION_BASELINE_OK');
