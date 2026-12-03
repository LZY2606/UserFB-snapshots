import fs from 'node:fs';
import vm from 'node:vm';
const root=new URL('../Source/WebInspectorUI/UserInterface/',import.meta.url);
function loadStandalone(name,functionName){const text=fs.readFileSync(new URL(name,root),'utf8');const start=text.indexOf('function '+functionName+'(');const end=text.indexOf('\n}',start)+2;if(start<0||end<=start)throw Error('Missing standalone utility');vm.runInThisContext(text.slice(start,end),{filename:name+':'+functionName});}
function load(name){vm.runInThisContext(fs.readFileSync(new URL(name,root),'utf8'),{filename:name});}
export async function createInspector(){
 globalThis.window=globalThis;
 globalThis.WI={};
 globalThis.InspectorFrontendHost={inspectionLevel:1};
 globalThis.InspectorBackend={hasCommand:()=>false,Enum:{Debugger:{}}};
 globalThis.isWebInspectorConsoleEvaluationScript=()=>false;globalThis.isWebKitInternalScript=()=>false;
 const reportedErrors=[];
 // The fixed production reporter (Base/Main.js) reports without rethrowing.
 WI.reportInternalError=(error,details={})=>{reportedErrors.push({error,details});};
 WI.unlocalizedString=s=>s;WI.UIString=s=>s;
 WI.engineeringSettingsAllowed=()=>false;
 WI.ObjectStore={toJSONSymbol:Symbol('store')};
 WI.ReferencePage={JavaScriptBreakpoints:'javascript-breakpoints'};
 // Browser collection extensions used by the unmodified inspector sources.
 if(!Map.prototype.getOrInsert)Map.prototype.getOrInsert=function(k,v){if(!this.has(k))this.set(k,v);return this.get(k);};
 if(!Map.prototype.getOrInsertComputed)Map.prototype.getOrInsertComputed=function(k,f){if(!this.has(k))this.set(k,f(k));return this.get(k);};
 if(!Object.getOwnPropertyDescriptor(Map.prototype,'firstValue'))Object.defineProperties(Map.prototype,{firstValue:{get(){return this.values().next().value;}},lastKey:{get(){return [...this.keys()].at(-1);}}});
 if(!Array.prototype.remove)Array.prototype.remove=function(x,all=false){let i;do{i=this.indexOf(x);if(i>=0)this.splice(i,1);}while(all&&i>=0);return this;};
 if(!Set.prototype.take)Set.prototype.take=function(x){const found=this.has(x);this.delete(x);return found;};
 String.prototype.format??=function(...args){let i=0;return this.replace(/%[sd]/g,()=>String(args[i++]));};
 Object.shallowCopy??=(x)=>Array.isArray(x)?x.slice():{...x};
 load('Base/Multimap.js');load('Base/IterableWeakSet.js');load('Base/Object.js');
 const pending=[];
 class Service extends WI.Object {}
 Service.Event=new Proxy({},{get:(_,key)=>String(key)});
 for(const name of ['TimelineManager','AuditManager','TargetManager','NetworkManager','Frame'])WI[name]=class extends Service {};
 for(const [instance,type]of [['timelineManager','TimelineManager'],['auditManager','AuditManager'],['targetManager','TargetManager'],['networkManager','NetworkManager']])WI[instance]=new WI[type];
 WI.networkManager.frames=[];WI.networkManager.mainFrame=null;
 WI.networkManager.resourcesForURL=()=>[];
 WI.Setting=class extends WI.Object {
  static Event={Changed:'setting-changed'};static isFirstLaunch=false;
  constructor(name,value){super();this.name=name;this._value=value;}
  get value(){return this._value;}set value(v){this._value=v;this.dispatchEventToListeners('setting-changed');}
 };
 WI.settings={blackboxBreakpointEvaluations:new WI.Setting('blackbox',false)};
 WI.Target=class extends Service {
  static registerInitializationPromise(p){pending.push(p);}
  hasDomain(name){return name==='Debugger';}
  constructor(){super();this.isDestroyed=false;this.calls=[];this.callbacks=[];this.scripts=new Map;
   this.DebuggerAgent={setPauseOnExceptions:{invoke:args=>this.calls.push({kind:'config',args})},setBreakpoint:{invoke:(args,cb)=>{this.calls.push({kind:'set',args});this.callbacks.push(cb);}},setBreakpointByUrl:{invoke:(args,cb)=>{this.calls.push({kind:'url',args});this.callbacks.push(cb);}},removeBreakpoint:(id,cb)=>{this.calls.push({kind:'remove',id});cb?.(null);}};
  }
  resourcesForURL(){return [];} addScript(script){this.scripts.set(script.id,script);}
 };
 const store={async getAll(){return [];},putObject(){},deleteObject(){},associateObject(){}};
 WI.objectStores={breakpoints:store,symbolicBreakpoints:store};
 loadStandalone('Base/Utilities.js','resolveDotsInPath');loadStandalone('Base/Utilities.js','parseMIMEType');loadStandalone('Base/Utilities.js','isEmptyObject');
 load('Base/URLUtilities.js');load('Base/MIMETypeUtilities.js');
 for(const name of ['Revision','SourceCodeRevision','SourceCode','ResourceTimingData','Resource','TextRange','SourceCodePosition','SourceCodeLocation','Script','SourceMapResource','SourceMap','BreakpointAction','Breakpoint','JavaScriptBreakpoint','DebuggerData'])load('Models/'+name+'.js');
 WI.SymbolicBreakpoint=class extends WI.Breakpoint {static supported(){return false;}};
 load('Controllers/DebuggerManager.js');
 load('Views/View.js');load('Views/TextEditor.js');load('Views/SourceCodeTextEditor.js');
 const target=new WI.Target;WI.targets=[target];WI.mainTarget=target;
 const manager=new WI.DebuggerManager;WI.debuggerManager=manager;
 manager._allExceptionsBreakpointSetting.value=null;manager._uncaughtExceptionsBreakpointSetting.value=null;
 await Promise.all(pending);
 target.calls.length=0;target.callbacks.length=0;
 return {WI,manager,target,reportedErrors,
  script({id='script-1',url='https://local.invalid/app.js',startLine=0,startColumn=0}={}){
   const script=new WI.Script(target,id,new WI.TextRange(startLine,startColumn,startLine+30,0),url,WI.Script.SourceType.Program,false,null,null,null,null,null);
   manager.dataForTarget(target).addScript(script);target.addScript(script);return script;
  },
  async map(script,payload){const map=await WI.SourceMap.fromJSON(script,'https://local.invalid/app.js.map',payload);script.addSourceMap(map);return map;},
  respond(index,id,locations,error=null){const cb=target.callbacks[index];if(!cb)throw Error('No callback '+index);cb(error,id,locations);}
 };
}
