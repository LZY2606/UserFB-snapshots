const assert=require('node:assert/strict');
const {spawnSync}=require('node:child_process');
const path=require('node:path');
async function main(){
  const base=spawnSync(process.execPath,[path.join(__dirname,'baseline.cjs')],{stdio:'inherit'});
  assert.equal(base.status,0,'production baseline failed');
  const tests=require('../test/geometry-inheritance.cjs');
  for(const group of ['groups','layout','history']){
    assert.equal(typeof tests[group],'function',`missing group ${group}`);
    let count=0;const check={};
    for(const name of ['ok','equal','deepEqual','notEqual','throws'])
      check[name]=(...args)=>{assert[name](...args);count++;};
    await tests[group]({check});
    assert.ok(count>0,`empty group ${group}`);
    console.log(`TARGET ${group} assertions=${count}`);
  }
}
main().catch(e=>{console.error(e);process.exitCode=1;});
