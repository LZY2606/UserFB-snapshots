const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const assert = require('node:assert/strict');
const {spawnSync} = require('node:child_process');
const mode = process.argv[2];
if (!['baseline','target'].includes(mode)) throw Error('Usage: node task_support/run.cjs baseline|target');
const root = path.resolve(__dirname,'..');
const target = mode==='baseline' ? path.join(__dirname,'baseline.js') : path.join(root,'test/plugin-lifecycle.js');
if (!fs.existsSync(target) || !fs.readFileSync(target,'utf8').trim()) throw Error('Missing or empty test script: '+path.relative(root,target));
const p=spawnSync(process.execPath,[path.join(__dirname,'build.cjs')],{cwd:root,encoding:'utf8'});
process.stdout.write(p.stdout||'');process.stderr.write(p.stderr||'');if(p.status!==0)process.exit(1);
const env={...require('./dom.cjs'),console,crypto:require('node:crypto').webcrypto};env.window=env;env.self=env;
const context=vm.createContext(env);
vm.runInContext(fs.readFileSync(path.join(root,'.task-build/phosphor.js'),'utf8'),context,{filename:'phosphor.js',timeout:10000});
vm.runInContext(fs.readFileSync(target,'utf8'),context,{filename:path.relative(root,target),timeout:10000});
const groups=mode==='baseline'?['registry','application']:['owned_layers','activation_failure','dependency_unload','cleanup_recovery'];
const counts={};let current=null;let finished=false;
const count=()=>{assert.ok(current,'Assertion outside group');counts[current]++;};
const check={
 async group(name,fn){assert.ok(groups.includes(name)&&!(name in counts)&&!current,'Invalid/repeated group');current=name;counts[name]=0;try{await fn();assert.ok(counts[name]>0,'No assertions: '+name);}finally{current=null;}},
 equal(a,b){count();assert.equal(a,b);},
 deepEqual(a,b){count();assert.deepEqual(JSON.parse(JSON.stringify(a)),JSON.parse(JSON.stringify(b)));},
 ok(value){count();assert.ok(value);},
 async rejects(fn,predicate){count();let caught=false;try{await fn();}catch(error){caught=true;if(predicate)assert.ok(predicate(error),'Unexpected rejection');}assert.ok(caught,'Expected rejection');}
};
process.once('exit',()=>{if(!finished)process.exitCode=1;});
const timeout=setTimeout(()=>{console.error('Unfinished test promise');process.exit(1);},15000);
(async()=>{
 const name=mode==='baseline'?'runBaseline':'runPluginTests';assert.equal(typeof context[name],'function','Missing '+name);
 await context[name](context.P,check);
 assert.ok(groups.every(g=>counts[g]>0),'Missing assertion groups');
 console.log('TASK_RESULT '+JSON.stringify({ok:true,counts}));
 console.log(mode==='baseline'?'BASELINE_OK':'PLUGIN_LIFECYCLE_OK');finished=true;
})().catch(error=>{console.error(error.stack||error);process.exitCode=1;}).finally(()=>clearTimeout(timeout));
