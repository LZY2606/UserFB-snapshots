import { test, after } from 'node:test';
import assert from 'node:assert/strict';
const required=['structural','transaction','compatibility'];
const counts=new Map(required.map(g=>[g,{cases:0,checks:0}]));
export function contract(group,name,body){
 if(!counts.has(group)||typeof body!=='function')throw new TypeError('Unknown group or body');
 test(group+': '+name,async()=>{
  let checks=0;
  const check=(value,message)=>{checks++;assert.ok(value,message)};
  await body(check);
  assert.ok(checks>0,'A contract must execute assertions');
  counts.get(group).cases++;counts.get(group).checks+=checks;
 });
}
after(()=>{
 let total=0;
 for(const [group,n] of counts){
  assert.ok(n.cases>0&&n.checks>0,'Missing executed group '+group);
  total+=n.checks;
 }
 console.log('CONTRACT_COMPLETE groups=3 checks='+total);
});
