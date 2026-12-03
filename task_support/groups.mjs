import assert from 'node:assert/strict';
export const groups=['pagination','replicas','reflow','references'];
export function validate(target){for(const g of groups)assert.equal(typeof target[g],'function','missing '+g)}
export async function run(target,browser){
 validate(target);
 for(const group of groups){
  let n=0;const checked=new Proxy(assert,{apply(fn,ctx,args){n++;return Reflect.apply(fn,ctx,args)},get(fn,key){const v=fn[key];return typeof v==='function'?(...args)=>{n++;return v(...args)}:v}});
  await target[group]({assert:checked,browser});
  assert.ok(n>=3,group+' must execute at least three assertions');console.log('PASS',group,n);
 }
 console.log('TARGET_COMPLETE');
}
