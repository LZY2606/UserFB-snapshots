const fs=require('node:fs'),path=require('node:path'),{spawnSync}=require('node:child_process');
const target=path.resolve('task_support/feature.test.cjs');
if(!fs.existsSync(target)){console.error('Missing feature tests');process.exit(2);}
const r=spawnSync(process.execPath,['--require',path.resolve('task_support/assert-track.cjs'),'--test','--test-reporter=tap',target],{encoding:'utf8'});
process.stdout.write(r.stdout||'');process.stderr.write(r.stderr||'');
const out=(r.stdout||'')+'\n'+(r.stderr||'');
const tests=out.match(/^# tests (\d+)$/m), passed=out.match(/^# pass (\d+)$/m);
const counts=[...out.matchAll(/ASSERTIONS:(\d+)/g)].reduce((n,m)=>n+Number(m[1]),0);
if(r.status!==0||!tests||Number(tests[1])<4||!passed||Number(passed[1])!==Number(tests[1])||counts<8)process.exit(3);
console.log('FEATURE_TESTS_AND_ASSERTIONS_OK');
