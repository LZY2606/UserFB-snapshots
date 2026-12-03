'use strict';
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const { EventEmitter } = require('node:events');
const root = path.resolve(__dirname, '..');

// The complete upstream main/preload modules run here. Native windows, disk,
// networking and automatic updates are ports controlled by the test host.
function loadMain(options = {}) {
  const handles = new Map(), listeners = new EventEmitter(), instances = [], disk = new Map();
  let nextId = 1;
  class BrowserWindow extends EventEmitter {
    constructor(options = {}) {
      super(); this.id = nextId++; this.options = options; this.dead = false;
      this.visible = options.show !== false; this.bounds = {x:100,y:100,width:600,height:400};
      this.webContents = new EventEmitter(); this.webContents.id = this.id;
      this.messages = [];
      this.webContents.send = (channel,...args) => {this.messages.push({channel,args}); this.rendererBus?.emit(channel,{},...args);};
      this.webContents.setWindowOpenHandler = () => {};
      this.webContents.getURL = () => 'file:///jmd/index.html';
      this.webContents.isDestroyed = () => this.dead;
      instances.push(this);
    }
    static fromWebContents(wc) { return instances.find(w=>w.webContents===wc && !w.dead); }
    static getAllWindows() { return instances.filter(w=>!w.dead); }
    static getFocusedWindow() { return instances.find(w=>w.focused&&!w.dead); }
    loadFile() { return Promise.resolve(); }
    loadURL() { return Promise.resolve(); }
    show() {this.visible=true;}
    focus() {for(const w of instances)w.focused=false;this.focused=true;this.emit('focus');}
    isDestroyed() {return this.dead;}
    isMinimized() {return false;}
    isVisible() {return this.visible;}
    getBounds() {return this.bounds;}
    getSize() {return [this.bounds.width,this.bounds.height];}
    setPosition(x,y) {this.bounds.x=x;this.bounds.y=y;}
    destroy() {if(!this.dead){this.dead=true;this.emit('closed');}}
    close() {this.emit('close',{preventDefault(){}});}
    setTitle(){} setDocumentEdited(){} setRepresentedFilename(){} setBackgroundColor(){}
  }
  const app = new EventEmitter(); app.isPackaged=true;
  app.whenReady=()=>({then(){}}); app.getPath=()=>'/tmp/jmd-headless'; app.quit=()=>app.emit('quit');
  const ipcMain={handle:(name,fn)=>handles.set(name,fn),on:(...args)=>listeners.on(...args),removeHandler:name=>handles.delete(name)};
  const electron={app,BrowserWindow,ipcMain,protocol:{registerSchemesAsPrivileged(){},handle(){}},
    Menu:{buildFromTemplate:x=>x,setApplicationMenu(){}},
    dialog:{showSaveDialog:async()=>({canceled:true}),showMessageBox:async()=>({response:2})},
    screen:{getDisplayNearestPoint:()=>({workArea:{x:0,y:0,width:1920,height:1080}})},shell:{},net:{fetch(){throw Error('network unavailable');}}};
  const fakeFS={writeFile:async(p,s)=>disk.set(p,s),readFile:async p=>{if(!disk.has(p))throw Error('missing file');return disk.get(p);}};
  const localRequire = spec => {
    if(spec==='electron')return electron;
    if(spec==='./updater')return {checkForUpdates(){},checkOnStartup(){},cancelPendingInstall(){}};
    if(spec==='node:fs/promises')return fakeFS;
    if(spec==='node:fs')return {readFileSync(){throw Error('no persisted settings');},watch(){return {close(){}};}};
    if(spec.startsWith('./')||spec.startsWith('../'))return require(path.resolve(root,'electron',spec));
    return require(spec);
  };
  const module={exports:{}};
  const source=fs.readFileSync(path.join(root,'electron/main.js'),'utf8');
  const context={require:localRequire,module,exports:module.exports,__dirname:path.join(root,'electron'),process,console,URL,setTimeout:options.setTimeout ?? setTimeout,clearTimeout:options.clearTimeout ?? clearTimeout};
  vm.runInNewContext(source+'\nmodule.exports={createWindow};',context,{filename:'electron/main.js'});
  return {app,electron,handles,listeners,instances,disk,createWindow:module.exports.createWindow,
    invoke:(channel,sender,...args)=>handles.get(channel)({sender},...args),
    send:(channel,sender,...args)=>listeners.emit(channel,{sender},...args)};
}

function loadPreload(host, win) {
  let bridge;
  const bus = new EventEmitter();win.rendererBus=bus;
  const ipcRenderer={invoke:(channel,...args)=>Promise.resolve(host.invoke(channel,win.webContents,...args)),
    send:(channel,...args)=>host.send(channel,win.webContents,...args),
    on:(...args)=>bus.on(...args),off:(...args)=>bus.off(...args)};
  const context={require:spec=>{if(spec!=='electron')throw Error(spec);return {ipcRenderer,contextBridge:{exposeInMainWorld:(_name,value)=>bridge=value},webUtils:{getPathForFile:f=>f.path}};},process,console};
  vm.runInNewContext(fs.readFileSync(path.join(root,'electron/preload.js'),'utf8'),context,{filename:'electron/preload.js'});
  return bridge;
}

// Execute named, unmodified production declarations, rather than copies of
// their algorithm. The renderer UI imports are not evaluated by this host.
// New implementations can expose their lifecycle module directly to tests.
function rendererFunctions(names, bindings) {
  const source=fs.readFileSync(path.join(root,'src/main.js'),'utf8');
  const declarations=names.map(name=>{
    const match=new RegExp('(?:async )?function '+name+'\\(').exec(source);
    if(!match)throw Error('missing production function '+name);
    const end=source.indexOf('\n}',match.index);
    if(end<0)throw Error('unterminated '+name);
    return source.slice(match.index,end+2);
  }).join('\n');
  const context={...bindings,console,Promise,Map,Set};
  vm.createContext(context);vm.runInContext(declarations,context,{filename:'src/main.js declarations'});
  return {context,call:(name,...args)=>context[name](...args)};
}

// The transfer coordinator is a plain ESM factory with no DOM dependencies.
// Load the actual production source (stripping only the ESM `export` keyword)
// so tests drive the real once-only ticket bookkeeping, not a copy of it.
function loadTransferCoordinator() {
  const source=fs.readFileSync(path.join(root,'src/transfer.js'),'utf8')
    .replace(/export\s+function\s+createTransferCoordinator/, 'function createTransferCoordinator');
  const context={console,Promise,Map,Set};
  vm.createContext(context);
  vm.runInContext(source+'\nthis.createTransferCoordinator=createTransferCoordinator;',context,{filename:'src/transfer.js'});
  return context.createTransferCoordinator;
}
module.exports={loadMain,loadPreload,rendererFunctions,loadTransferCoordinator};
