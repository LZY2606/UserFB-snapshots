'use strict';
const assert=require('node:assert/strict');
const path=require('node:path');
const cases=require(path.resolve('tests/bframes.cjs'));
assert.ok(Array.isArray(cases)&&cases.length>0,'nonempty test registry');
let total=0;
for(const group of ['prediction','reorder','compatibility']) {
  let ran=0,checks=0;
  for(const item of cases.filter(x=>x.group===group)) {
    assert.equal(typeof item.name,'string');assert.equal(typeof item.run,'function');
    let count=0;
    const result=item.run((condition,message)=>{count++;assert.ok(condition,message);});
    assert.ok(!result||typeof result.then!=='function','synchronous tests required');
    assert.ok(count>0,'case must assert content');
    checks+=count;ran++;total++;
  }
  assert.ok(ran>0&&checks>0,'missing group '+group);
  console.log(`GROUP ${group} cases=${ran} checks=${checks} COMPLETE`);
}
assert.equal(total,cases.length,'unknown group');
console.log(`TARGET_COMPLETE cases=${total}`);
