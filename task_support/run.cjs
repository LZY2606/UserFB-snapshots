const fs=require('node:fs'),path=require('node:path'),assert=require('node:assert/strict');
const {load}=require('./platform.cjs');
(async()=>{
 if(process.argv[2]==='baseline')return require('./baseline.cjs')();
 if(process.argv[2]!=='target')throw Error('usage: node task_support/run.cjs baseline|target');
 await require('./baseline.cjs')();
 for(const [file,groups] of [['test/linked-cels.cjs',['edit','structure','roundtrip','history']],['examples/linked-cels.cjs',['example']]]){
  const resolved=path.resolve(__dirname,'..',file);if(!fs.existsSync(resolved))throw Error('missing '+file);
  const mod=require(resolved);assert.equal(typeof mod.run,'function',file+' exports run');let counts=new Map(groups.map(g=>[g,0]));
  await mod.run({load,check(g,condition,message){assert(counts.has(g),'unknown group '+g);assert.equal(typeof condition,'boolean');assert(condition,message);counts.set(g,counts.get(g)+1);}});
  for(const g of groups)assert(counts.get(g)>0,'empty group '+g);
 }
 console.log('TARGET_OK');
})().catch(e=>{console.error(e);process.exitCode=1;});
