import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
const require=createRequire(import.meta.url);const analyze=require('../index.js');
assert.equal(analyze('a?'),true);
assert.equal(typeof analyze.createSession,'function');
const small=analyze.createSession('a?|b?',{maxRepetitions:1,maxEvidence:8});
const before=small.snapshot();assert.equal(before.done,false);
assert.throws(()=>small.step(0),RangeError);assert.deepEqual(small.snapshot(),before);
let a=before;for(let i=0;i<100&&!a.done;i++)a=small.step(1);
assert.equal(a.done,true);assert.equal(a.safe,false);assert.ok(a.evidence.length>0);
const large=analyze.createSession('a?|b?',{maxRepetitions:1,maxEvidence:8});
assert.deepEqual(a,large.step(100));assert.equal(before.done,false);
const valid=analyze.createSession('a?',{maxRepetitions:2,maxEvidence:8}).step(100);
assert.equal(valid.done,true);assert.equal(valid.safe,true);
console.log('FIXED_PROBE_OK regex resumed traversal');

assert.throws(()=>analyze.createSession('('),SyntaxError);
