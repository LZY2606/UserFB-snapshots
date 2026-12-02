import assert from 'node:assert/strict';
import {ShadowFaceAtlas} from '../src/scene/lighting/shadow-face-atlas.js';
const pool=new ShadowFaceAtlas(32,16);
const request={id:7,type:'spot',faceSize:16,priority:1};
const checkAllocation=a=>{
 assert.equal(a.id,7);assert.equal(a.faces.length,1);
 assert.equal(a.faces[0].length,3);
 for(const n of a.faces[0])assert.ok(Number.isFinite(n),'API_FINITE');
 assert.deepEqual(a.faces[0],[0,0,16]);
};
const a=pool.update([request]);
assert.equal(a.allocations.length,1);assert.deepEqual(a.rejected,[]);assert.deepEqual(a.moved,[7]);
checkAllocation(a.allocations[0]);checkAllocation(pool.get(7));
a.allocations[0].faces[0][0]=99;checkAllocation(pool.get(7));
const b=pool.update([request]);checkAllocation(b.allocations[0]);assert.deepEqual(b.moved,[]);
console.log('API_CONSUMER_OK');
