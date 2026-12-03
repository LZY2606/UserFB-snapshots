'use strict';
const {test} = require('node:test');
const assert = require('node:assert/strict');
const {loadMain,loadPreload,rendererFunctions}=require('../task_support/lifecycle.cjs');

test('production main and preload transfer without recipient acknowledgement',async()=>{
 const host=loadMain();const source=host.createWindow();const target=host.createWindow();
 source.bounds={x:800,y:100,width:500,height:400};target.bounds={x:100,y:100,width:500,height:400};target.focus();
 const bridge=loadPreload(host,source);const receiver=loadPreload(host,target);let adopted;
 receiver.onTabAdopt(doc=>{adopted=doc;});
 const tab={id:7,path:'/docs/shared.md',content:'edited',saved:'old'};let removed=0;
 const renderer=rendererFunctions(['detachTab'],{bridge,tabs:[tab,{id:8}],textOf:t=>t.content,
  removeTab:t=>{assert.equal(t,tab);removed++;},flash(){},nameOf:t=>t.path});
 assert.equal(await renderer.call('detachTab',tab,{x:200,y:200}),true);
 assert.equal(adopted.content,'edited');assert.equal(adopted.saved,'old');assert.equal(removed,1);
 assert.equal(host.handles.has('tab:detach'),true);
 console.log('BASELINE_HANDOFF receiver_ack=absent source_removed=1 content=edited saved=old');
});

test('new recipient has not loaded when production removes source tab',async()=>{
 const host=loadMain();const source=host.createWindow();const bridge=loadPreload(host,source);
 const tab={id:1,path:null,content:'draft',saved:''};let removed=0;
 const renderer=rendererFunctions(['detachTab'],{bridge,tabs:[tab,{id:2}],textOf:t=>t.content,
  removeTab:()=>removed++,flash(){},nameOf:()=> 'Untitled'});
 assert.equal(await renderer.call('detachTab',tab,{x:1400,y:500}),true);
 const target=host.instances[1];assert.ok(target);assert.equal(target.messages.length,0);assert.equal(removed,1);
 target.webContents.emit('did-finish-load');assert.equal(target.messages.length,1);
 assert.equal(target.messages[0].args[0].content,'draft');
 console.log('BASELINE_LOAD source_removed_before_did_finish_load=1');
});

test('save baseline captures bytes but writes receipt to then-active tab',async()=>{
 let resolve;const pending=new Promise(r=>resolve=r);
 const a={path:'/docs/a.md',saved:'old-a'},b={path:'/docs/b.md',saved:'old-b'};
 const renderer=rendererFunctions(['save'],{active:a,bridge:{save:()=>pending,basename:p=>p},
  previewEditor:{commit(){}},editor:{getValue:()=> 'written-a'},lastWritten:new Map(),
  preview:{setBasePath(){}},refreshChrome(){},flash(){}});
 const saving=renderer.call('save');renderer.context.active=b;resolve({path:'/docs/a.md'});await saving;
 assert.equal(a.saved,'old-a');assert.equal(b.path,'/docs/a.md');assert.equal(b.saved,'written-a');
 // Normal control: without switching active, the captured content is recorded.
 const normal=rendererFunctions(['save'],{active:a,bridge:{save:async()=>({path:'/docs/a.md'}),basename:p=>p},
  previewEditor:{commit(){}},editor:{getValue:()=> 'normal'},lastWritten:new Map(),preview:{setBasePath(){}},refreshChrome(){},flash(){}});
 await normal.call('save');assert.equal(a.saved,'normal');
 console.log('BASELINE_SAVE switched_active_receives_receipt=1 normal_control=pass');
});
