const fs=require('node:fs'),assert=require('node:assert/strict');
const rows=fs.readFileSync(process.argv[2],'utf8').split('\n').filter(Boolean).map(JSON.parse);
for(const name of process.argv.slice(3)){
 assert(rows.some(x=>x.Action==='pass'&&x.Test===name),'missing passing '+name);
 if(name.startsWith('TestParallelRegions/')) assert(rows.some(x=>x.Test===name&&Number((x.Output||'').match(/CHECKS_EXECUTED:(\d+)/)?.[1])>=3),'no actual checks in '+name);
}
assert(!rows.some(x=>x.Action==='fail'||x.Action==='build-fail'),'test failed');
console.log('PRODUCTION_BASELINE_OK:'+process.argv.slice(3).length);
