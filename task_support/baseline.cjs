'use strict';
const assert=require('node:assert/strict');const path=require('node:path');const ar=require('../architect');
const raw=()=>[{packagePath:'./demos/calculator/plugins/db'}];
const resolveAsync=config=>new Promise((ok,no)=>ar.resolveConfig(config,process.cwd(),(err,c)=>err?no(err):ok(c)));
const create=config=>new Promise((ok,no)=>ar.createApp(config,(err,app)=>err?no(err):ok(app)));
const load=(app,config)=>new Promise((ok,no)=>app.loadAdditionalPlugins(config,(err,a)=>err?no(err):ok(a)));
(async()=>{
 const sync=ar.resolveConfig(raw(),process.cwd());const asyncConfig=await resolveAsync(raw());
 assert.deepEqual(sync[0].provides,['database']);assert.deepEqual(sync[0].consumes,[]);assert.equal(sync[0].setup,asyncConfig[0].setup);
 const order=[],closed=[];let captured;
 const query={packagePath:'plugins/query',consumes:['database'],provides:['query'],setup(options,imports,register){order.push('query');captured=imports.database;process.nextTick(()=>register(null,{query:{read:key=>new Promise(ok=>imports.database.get(key,ok))},onDestroy(){closed.push('query')}}))}};
 const db=asyncConfig[0],original=db.setup;db.setup=function(o,i,r){order.push('database');original(o,i,r)};
 const app=await create([query,db]);assert.deepEqual(order,['database','query']);assert.equal(captured,app.getService('database'));
 app.getService('database').put('alpha',{total:7},()=>{});app.getService('database').put('beta',{total:11},()=>{});
 assert.equal((await app.getService('query').read('alpha')).total,7);assert.equal((await app.getService('query').read('beta')).total,11);
 const events=[];app.on('service',name=>events.push(name));
 await load(app,[{packagePath:'plugins/audit',consumes:['query'],provides:['audit'],setup(o,i,r){assert.equal(i.query,app.getService('query'));process.nextTick(()=>r(null,{audit:{sample:()=>i.query.read('beta')},onDestroy(){closed.push('audit')}}))}}]);
 assert.equal((await app.getService('audit').sample()).total,11);assert.deepEqual(events,['audit']);assert.ok(app.pluginToPackage.audit);
 // The group node shape that the original baseline rejected before setup is
 // now a supported composition layer: the inner plugin keeps its local name
 // "database", and only the explicitly exported alias is visible at root.
 let groupRan=0;
 const groupApp=await new Promise((ok,no)=>ar.createApp([{group:'west',imports:{},exports:{publicDatabase:'database'},plugins:[{packagePath:'plugins/unused',provides:['database'],consumes:[],setup(o,i,r){groupRan++;r(null,{database:{ok:true}})}}]}],(err,a)=>err?no(err):ok(a)));
 assert.equal(groupRan,1);assert.equal(groupApp.getService('publicDatabase').ok,true);assert.equal(groupApp.services.database,undefined);assert.deepEqual(groupApp.pluginToPackage.publicDatabase.scopePath,['west']);
 groupApp.destroy();
 app.destroy();assert.deepEqual(closed,['query','audit']);app.destroy();assert.equal(closed.length,2);
 console.log('BASELINE_OK dependency=query_after_database sync_async_metadata=match db_values=7,11 additional=audit groups_supported=west_scopePath');
})().catch(e=>{console.error(e);process.exitCode=1});
