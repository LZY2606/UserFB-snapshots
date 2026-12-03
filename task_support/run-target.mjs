import assert from 'node:assert/strict';
const required=["records", "groups", "adapter"];
const {cases}=await import('./feature.test.mjs');
assert.ok(Array.isArray(cases)&&cases.length>0,'cases must be nonempty');
assert.deepEqual(cases.map(c=>c.name).sort(),[...required].sort(),'one case per required group');
let total=0;
for(const item of cases){
  assert.equal(typeof item.run,'function');let count=0;
  const check=Object.freeze(Object.fromEntries(['ok','equal','deepEqual','throws'].map(name=>[name,(...args)=>{count++;return assert[name](...args);}])));
  await item.run(check);assert.ok(count>0,`${item.name}: no assertions`);total+=count;
}
console.log(`TARGET_OK groups=${required.length} assertions=${total}`);
