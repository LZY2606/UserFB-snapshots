import assert from 'node:assert/strict';
const required=['relative_nested','frames','syntax','pull_order','prefix_error','cancel_load','concurrent','http'];
const seen=new Set();const m=await import('./stream.test.mjs');
assert.equal(typeof m.default,'function','Export default async function run(caseOf)');
await m.default(async(name,fn)=>{assert.ok(required.includes(name)&&!seen.has(name),'Unknown or repeated case');let n=0;
const checks=Object.fromEntries(['equal','deepEqual','ok','notEqual','throws','rejects'].map(k=>[k,(...a)=>{n++;return assert[k](...a);} ]));
await fn(checks);assert.ok(n>0,'Empty case '+name);seen.add(name);});
assert.deepEqual([...seen].sort(),[...required].sort(),'Missing cases');console.log('STREAM_CHECKS_OK cases='+seen.size);
