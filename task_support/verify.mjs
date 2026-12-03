import assert from 'node:assert/strict';
const required=['nested_counts','negative_branch','namespace','repeated','edge_replacement','isolation','browser_snapshot'];
const seen=new Set();
const module=await import('./preview.test.mjs');
assert.equal(typeof module.default,'function','Export default async function run(caseOf)');
await module.default(async(name,fn)=>{
 assert.ok(required.includes(name)&&!seen.has(name),'Unknown or repeated case');
 let n=0;const checks=Object.fromEntries(['equal','deepEqual','ok','notEqual','throws','rejects'].map(k=>[k,(...a)=>{n++;return assert[k](...a);} ]));
 await fn(checks);assert.ok(n>0,'Empty case '+name);seen.add(name);
});
assert.deepEqual([...seen].sort(),[...required].sort(),'Missing cases');
console.log('PREVIEW_CHECKS_OK cases='+seen.size);
