import assert from 'node:assert/strict';
const mode=process.argv[2];
if(mode==='baseline') {
  await import('./baseline.mjs');
} else {
  const target=await import('../test/progressive-tree.mjs');
  for(const group of ['publication','measurement_anchor','collapse_lifecycle']) {
    assert.equal(typeof target[group],'function',`missing group ${group}`);
    let count=0;
    await target[group]({check(condition,message){count++;assert.ok(condition,message);},skip(){throw new Error('skipped group');}});
    assert.ok(count>0,`no checks in ${group}`);
    console.log(`TASK_GROUP_OK ${group} ${count}`);
  }
  console.log('TASK_CONTRACT_OK');
}
