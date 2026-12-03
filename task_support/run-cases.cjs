const assert=require('node:assert/strict');
const fs=require('node:fs');
const path=require('node:path');
const {pathToFileURL}=require('node:url');
const {HyperFormula}=require('../.task-build/index.js');
(async()=>{
 const target=path.resolve(__dirname,'../test/iterative-calculation.cjs');
 assert.ok(fs.existsSync(target),'Missing test/iterative-calculation.cjs');
 const cases=require(target).cases;
 for(const group of ['rounds','ranges','edits','failure']){
  assert.equal(typeof cases?.[group],'function',`Missing group ${group}`);
  let count=0,cells=0,open=true;
  const check={
   cell(hf,address,expected,tolerance=0){
    assert.ok(open,'Late assertion');assert.ok(hf instanceof HyperFormula,'Use a production workbook');
    const actual=hf.getCellValue(address);
    if(typeof expected==='number'){
     assert.ok(Number.isFinite(expected)&&Number.isFinite(actual),'Expected finite numeric cell');
     assert.ok(Math.abs(actual-expected)<=tolerance,`${JSON.stringify(address)}: ${actual} != ${expected}`);
    }else if(expected&&typeof expected==='object'&&expected.type){assert.equal(actual?.type,expected.type);}
    else{assert.deepEqual(actual,expected);}
    cells++;count++;
   },
   equal(actual,expected){assert.ok(open,'Late assertion');assert.deepEqual(actual,expected);count++;},
   throws(fn,error){assert.ok(open,'Late assertion');assert.throws(fn,error);count++;}
  };
  await cases[group]({HyperFormula,check});open=false;
  assert.ok(cells>=2,`${group} needs two production cell assertions`);
  console.log(`PASS ${group} assertions=${count}`);
 }
 console.log('SUITE_DONE 4');
})().catch(e=>{console.error(e);process.exitCode=1;});
