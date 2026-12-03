import test from 'node:test';
import assert from 'node:assert/strict';
import api from '../src/index.js';
test('branch tracking replaces active property reads',()=>{
 const s=api.observe({flag:true,a:1,b:10});const seen=[];
 api.computed(()=>seen.push(s.flag?s.a:s.b));
 s.a=2;s.flag=false;s.a=3;s.b=11;
 assert.deepEqual(seen,[1,2,10,11]);
});
test('nested proxy preserves identity and reports changed value',()=>{
 const s=api.observe({child:{n:2}});const child=s.child;const seen=[];
 api.computed(()=>seen.push(s.child.n));s.child.n=5;
 assert.equal(s.child,child);assert.deepEqual(seen,[2,5]);
});
test('manual batch publishes final state only',async()=>{
 const s=api.observe({a:1,b:2},{batch:true});const seen=[];
 api.computed(()=>seen.push(s.a+s.b));seen.length=0;
 s.a=3;s.b=4;assert.deepEqual(seen,[]);api.batch();
 assert.deepEqual(seen,[7]);await Promise.resolve();assert.deepEqual(seen,[7]);
});
test('disposed computation does not run on later mutation',()=>{
 const s=api.observe({n:1});let calls=0;
 const f=api.computed(()=>{calls++;return s.n});api.dispose(f);s.n=2;
 assert.equal(calls,1);assert.equal(s.n,2);
});
