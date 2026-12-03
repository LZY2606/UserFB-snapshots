const assert=require('node:assert/strict');const load=require('./load.cjs');
module.exports=function baseline(){
 let checks=0;function eq(a,b){checks++;assert.deepEqual(JSON.parse(JSON.stringify(a)),JSON.parse(JSON.stringify(b)));}
 const RED=load();RED.nodes.addWorkspace({id:'work',type:'tab',label:'Form editor',env:[]});
 RED.nodes.setNodeList([{id:'forms/step',module:'forms',name:'step',version:'1',types:['form-step']}]);
 RED.nodes.registerType('form-step',{category:'function',defaults:{name:{value:''},mode:{value:'check'}},inputs:1,outputs:1});
 const sf=(id,name,env)=>({id,type:'subflow',name,in:[],out:[],env});
 RED.nodes.addSubflow(sf('child','Validate',[{name:'LIMIT',type:'num',value:'5'}]));
 RED.nodes.addSubflow(sf('parent','Submit',[]));
 function add(id,z,type,env=[]){RED.nodes.add({id,z,type,env,name:'',mode:'check',x:10,y:20,_def:RED.nodes.getType(type),outputs:RED.nodes.getType(type).outputs,wires:[],changed:false});return RED.nodes.node(id);}
 add('step','child','form-step');add('nested','parent','subflow:child');
 const inherited=add('a','work','subflow:child');const explicit=add('b','work','subflow:child',[{name:'LIMIT',type:'num',value:'5'}]);
 eq(RED.nodes.subflow('child').instances.map(n=>n.id).sort(),['a','b','nested']);
 const saved=JSON.parse(JSON.stringify(RED.nodes.createCompleteNodeSet({credentials:false})));
 eq(saved.find(n=>n.id==='a').env,[]);eq(saved.find(n=>n.id==='b').env,[{name:'LIMIT',type:'num',value:'5'}]);
 eq(saved.find(n=>n.id==='step').mode,'check');
 const selected=JSON.parse(JSON.stringify(RED.nodes.createExportableNodeSet([RED.nodes.node('nested')],{credentials:false})));
 eq(selected.some(n=>n.id==='child'),true);eq(selected.some(n=>n.id==='step'),true);
 console.log('PRODUCTION_EXPORT_OK inherited=0 explicit=1 closure=child+step');
 // Use the actual importer in a second isolated editor model.
 const restored=load();restored.nodes.setNodeList([{id:'forms/step',module:'forms',name:'step',version:'1',types:['form-step']}]);
 restored.nodes.registerType('form-step',{category:'function',defaults:{name:{value:''},mode:{value:'check'}},inputs:1,outputs:1});
 restored.nodes.import(JSON.stringify(saved),{generateIds:false});
 eq(restored.nodes.node('a').env,[]);eq(restored.nodes.node('b').env.length,1);
 eq(restored.nodes.subflow('child').instances.map(n=>n.id).sort(),['a','b','nested']);
 console.log('PRODUCTION_IMPORT_OK instances=3');
 inherited.x=70;RED.nodes.dirty(true);RED.history.push({t:'move',nodes:[{n:inherited,ox:10,oy:20}],dirty:false});
 RED.history.pop();eq(inherited.x,10);eq(RED.nodes.dirty(),false);eq(RED.history.listRedo().length,1);
 RED.history.redo();eq(inherited.x,70);eq(RED.nodes.dirty(),true);eq(RED.nodes.node('a')===inherited,true);
 console.log('PRODUCTION_HISTORY_OK undo=10 redo=70 identity=true');
 // Existing bindings refer to a mutable definition, rather than a published version.
 RED.nodes.subflow('child').env[0].value='9';
 eq(RED.nodes.subflow(inherited.type.slice(8)).env[0].value,'9');eq(explicit.env[0].value,'5');
 console.log('MUTABLE_BINDING_WITNESS default=9 explicit=5');
 console.log('BASELINE_OK assertions='+checks);
};
if(require.main===module)module.exports();
