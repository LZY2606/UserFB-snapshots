'use strict';
const assert=require('node:assert/strict');
module.exports=async function consumer(ko){
  const source=ko.observable(2);
  const result=ko.computed({async:true,initialValue:0,read:async read=>(await read(source))*3});
  assert(ko.isComputed(result),'new option must create a computed');
  assert.equal(result(),0,'initial value must not be a Promise');
  assert.equal(typeof result.pending,'function','pending accessor missing');
  assert.equal(typeof result.error,'function','error accessor missing');
  async function waitFor(value){
    const deadline=Date.now()+1500;
    while(result.pending() && Date.now()<deadline)await new Promise(r=>setTimeout(r,1));
    assert.equal(result.pending(),false,'consumer did not settle');
    assert.equal(result.error(),null);
    assert.equal(result(),value);
  }
  try{
    await waitFor(6);
    source(4);
    await waitFor(12);
    console.log('CONSUMER_OK initial=0 first=6 updated=12');
  }finally{result.dispose();}
  assert.equal(source.getSubscriptionsCount(),0,'consumer leaked source subscription');
};
