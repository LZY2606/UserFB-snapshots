const path=require('node:path'),fs=require('node:fs'),assert=require('node:assert/strict'),cp=require('node:child_process');
(async()=>{
 if(process.argv[2]==='baseline')return require('./baseline.cjs')();
 if(process.argv[2]!=='target')throw Error('usage: node task_support/run.cjs baseline|target');
 const test=path.resolve(__dirname,'../test/zoned-occurrences.cjs'),demo=path.resolve(__dirname,'../examples/zoned-repeat.html');
 if(!fs.existsSync(test)||!fs.existsSync(demo))throw Error('missing requested test or example');
 const html=fs.readFileSync(demo,'utf8');assert(/calendar\.js/.test(html)&&/getOccurrences/.test(html)&&/editOccurrence/.test(html)&&/resetOccurrence/.test(html),'example must use production occurrence APIs');
 // Isolated host timezones prevent the first load from fixing a process-global zone.
 for(const zone of ['UTC','Asia/Tokyo']){
  const r=cp.spawnSync(process.execPath,[path.join(__dirname,'target-child.cjs')],{cwd:path.resolve(__dirname,'..'),env:{...process.env,TZ:zone},encoding:'utf8'});
  process.stdout.write(r.stdout||'');process.stderr.write(r.stderr||'');assert.equal(r.status,0,'target failed under '+zone);
 }
 console.log('TARGET_OK');
})().catch(e=>{console.error(e);process.exitCode=1;});
