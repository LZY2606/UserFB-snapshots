import fs from 'node:fs';
import {spawnSync} from 'node:child_process';
import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';
const marker='CHECK_RECEIPT:';
if(process.argv.includes('--worker')){
 const mod=await import(pathToFileURL(process.cwd()+'/test/checks.mjs'));
 assert.ok(Array.isArray(mod.checks));
 assert.deepEqual(mod.checks.map(x=>x.name).sort(),['counterexample','normal','recovery']);
 const results=[];
 for(const group of mod.checks){
  let assertions=0;
  const c={equal(a,b,msg){assert.deepEqual(a,b,msg);assertions++;},ok(v,msg){assert.ok(v,msg);assertions++;},deepEqual(a,b,msg){assert.deepEqual(a,b,msg);assertions++;}};
  assert.equal(typeof group.run,'function');await group.run(c);
  assert.ok(assertions>0,'check group did not perform assertions: '+group.name);
  results.push({name:group.name,assertions});
 }
 console.log(marker+JSON.stringify(results));
}else{
 assert.ok(fs.existsSync('test/checks.mjs'),'Implement test/checks.mjs with real application checks first');
 const run=spawnSync(process.execPath,['task_support/run-checks.mjs','--worker'],{encoding:'utf8',timeout:180000,maxBuffer:1048576});
 process.stdout.write(run.stdout||'');process.stderr.write(run.stderr||'');
 assert.equal(run.status,0,run.error?.message||'check subprocess failed');
 const receipts=(run.stdout||'').split('\n').filter(x=>x.startsWith(marker));
 assert.equal(receipts.length,1,'missing or duplicate completion receipt');
 const results=JSON.parse(receipts[0].slice(marker.length));assert.equal(results.length,3);
 assert.ok(results.every(x=>Number.isInteger(x.assertions)&&x.assertions>0));
 console.log('APPLICATION_CHECKS_OK');
}
