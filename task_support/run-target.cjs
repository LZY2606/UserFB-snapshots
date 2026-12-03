const fs=require('node:fs');
const path=require('node:path');
const assert=require('node:assert/strict');
const {spawnSync}=require('node:child_process');
const root=path.resolve(__dirname,'..');
const target=path.join(__dirname,'topology.test.cjs');
const names=['chains','validity','history','lifecycle'];
const prefix='TARGET_RESULT ';
if(process.argv[2]!=='--worker') {
  const result=spawnSync(process.execPath,[__filename,'--worker'],{cwd:root,encoding:'utf8'});
  process.stdout.write(result.stdout||''); process.stderr.write(result.stderr||'');
  assert.equal(result.status,0,'target process failed');
  const reports=(result.stdout||'').split('\n').filter(x=>x.startsWith(prefix));
  assert.equal(reports.length,1,'target did not complete its assertions');
  const report=JSON.parse(reports[0].slice(prefix.length));
  assert.deepEqual(Object.keys(report),names);
  for(const name of names) assert.ok(report[name]>0,'empty group: '+name);
} else {
  (async()=>{
    assert.ok(fs.existsSync(target),'add task_support/topology.test.cjs');
    const run=require(target);
    assert.equal(typeof run,'function','export an async function receiving group/check/equal/deepEqual');
    const report={}; let current=null;
    const count=()=>{assert.ok(current,'assertion outside group');report[current]++;};
    const api={
      group:async(name,fn)=>{
        assert.ok(names.includes(name),'unknown group '+name);
        assert.equal(current,null,'groups must run sequentially');
        assert.ok(!(name in report),'duplicate group '+name);
        report[name]=0;current=name;
        try {await fn(); assert.ok(report[name]>0,'empty group '+name);} finally {current=null;}
      },
      check:(value,message)=>{count();assert.ok(value,message);},
      equal:(actual,expected,message)=>{count();assert.equal(actual,expected,message);},
      deepEqual:(actual,expected,message)=>{count();assert.deepEqual(actual,expected,message);}
    };
    await run(api);
    assert.deepEqual(Object.keys(report),names,'run chains, validity, history, lifecycle in order');
    const example=path.join(root,'examples/topology.html');
    assert.ok(fs.existsSync(example)&&fs.statSync(example).size>0,'add examples/topology.html');
    console.log(prefix+JSON.stringify(report));
  })().catch(error=>{console.error(error);process.exitCode=1;});
}
