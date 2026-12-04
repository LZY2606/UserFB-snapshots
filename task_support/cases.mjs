import assert from 'node:assert/strict';
const suite=(await import('../test/morph-target.mjs')).default;
assert.ok(Array.isArray(suite)&&suite.length>=6);
for(const group of ['loader','sampling','skinning']) {
 const cases=suite.filter(x=>x.group===group);assert.ok(cases.length>=2);let total=0;const names=new Set();
 for(const entry of cases){assert.ok(entry.name&&!names.has(entry.name));names.add(entry.name);let n=0;await entry.run((condition,message)=>{n++;assert.ok(condition,message);});assert.ok(n>0,'no content checks');total+=n;}
 console.log(`GROUP ${group} cases=${cases.length} checks=${total} COMPLETE`);
}
console.log('MORPH_TARGET_COMPLETE');
