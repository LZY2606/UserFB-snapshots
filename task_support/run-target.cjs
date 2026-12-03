const assert=require('node:assert/strict');
const {spawnSync}=require('node:child_process');
const path=require('node:path');
const {pathToFileURL}=require('node:url');
async function main(){
  // The child loads the same runner with ESM resolution enabled.
  if(!process.env.CHART_SOURCE_LOADER){
    const result=spawnSync(process.execPath,['--loader',path.join(__dirname,'loader.mjs'),__filename],
      {stdio:'inherit',env:{...process.env,CHART_SOURCE_LOADER:'1'}});
    process.exitCode=result.status===null?1:result.status;return;
  }
  const base=spawnSync(process.execPath,['--loader',path.join(__dirname,'loader.mjs'),path.join(__dirname,'baseline.mjs')],{stdio:'inherit'});
  assert.equal(base.status,0,'production baseline failed');
  const tests=await import(pathToFileURL(path.join(__dirname,'../test/visible-y-range.mjs')));
  for(const group of ['clipping','stacking','updates']){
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
