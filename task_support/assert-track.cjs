const assert=require('node:assert/strict');let count=0;
for(const key of ['ok','equal','notEqual','deepEqual','notDeepEqual','strictEqual','notStrictEqual','deepStrictEqual','throws','doesNotThrow','rejects','doesNotReject']){
 const f=assert[key];if(typeof f==='function')assert[key]=function(...args){count++;return f.apply(this,args);};
}
process.on('exit',()=>process.stderr.write('ASSERTIONS:'+count+'\n'));
