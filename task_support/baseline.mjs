import assert from 'node:assert/strict';
const {default:van}=await import('../src/van.js');const s=van.state(3);assert.equal(s.val,3);s.val=8;assert.equal(s.val,8);assert.equal(s.oldVal,8);const derived=van.derive(()=>s.val*2);assert.equal(derived.val,16);
console.log('PRODUCTION_BASELINE_OK');
