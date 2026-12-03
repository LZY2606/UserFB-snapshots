/* A headless host for the upstream editor model; no canvas, jQuery UI or runtime. */
(function(global) {
 function createServices() {
  const copy = (v) => Array.isArray(v) ? v.map(copy) : v && typeof v === 'object' ? Object.fromEntries(Object.entries(v).map(([k,x])=>[k,copy(x)])) : v;
  const $ = function() { throw new Error('jQuery UI is outside this model host'); };
  $.extend = function(...args) {
   const deep=args[0]===true;if(deep)args.shift();const target=args.shift();
   for(const source of args)if(source)for(const [key,val] of Object.entries(source))target[key]=deep?copy(val):val;
   return target;
  };
  $.isArray=Array.isArray;
  let active='work'; const RED={
   settings:{},_:(key)=>key,notify:()=>({close(){}}),
   plugins:{getModule(){return undefined;}},
   utils:{validateTypedProperty(){return true;},getNodeLabel(n){return n.name||n.type;}},
   menu:{setDisabled(){}},palette:{add(){},remove(){}},
   editor:{validateNode(n){n.valid=true;}},
   view:{redraw(){},updateActive(){},select(){},activeWorkspace(){return active;}},
   workspaces:{active(){return active;},add(n){RED.nodes.addWorkspace(n);active=n.id;},refresh(){},contains(id){return !!RED.nodes.workspace(id);},show(id){active=id;},lock(){},unlock(){}},
   sidebar:{config:{refresh(){}}},subflow:{refresh(){}},
   actions:{add(){},invoke(){throw new Error('editor action outside model host');}}
  };
  return {RED,$};
 }
 global.createEditorServices=createServices;
 if(typeof module==='object'&&module.exports)module.exports={createServices};
})(globalThis);
