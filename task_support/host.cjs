// This is an explicit OS/UI boundary host, not an Electron implementation.
// Application/window/document/dialog/IPC logic is read unchanged from app/.
const {EventEmitter}=require('node:events');
const vm=require('node:vm');
const fs=require('node:fs');
const path=require('node:path');
const Module=require('node:module');
const root=path.resolve(__dirname,'..');
exports.createHost=function({platform='linux'}={}) {
  let nextId=0,focused,choice=0,quitCalls=0;
  const windows=new Map(),writes=[],trace=[],rendererBuses=new Map();
  let abrApp;
  const app=new EventEmitter();
  Object.assign(app,{
    quit(){quitCalls++;const e={defaultPrevented:false,preventDefault(){this.defaultPrevented=true;}};
      app.emit('before-quit',e);trace.push(['app.quit',e.defaultPrevented]);},
    requestSingleInstanceLock:()=>true,releaseSingleInstanceLock(){trace.push(['release-lock']);},
    getPath:()=>'/tmp',getName:()=> 'Abricotine',getVersion:()=> '1.1.4',
  });
  class BrowserWindow extends EventEmitter {
    constructor(options={}){super();this.id=++nextId;this.options=options;this.destroyed=false;
      this.webContents=new EventEmitter();this.webContents.id=this.id;
      this.webContents.send=(...args)=>{trace.push(['send',this.id,...args]);this.webContents.emit('sent',...args);
        rendererBuses.get(this.id)?.emit(args[0],{},...args.slice(1));};
      this.webContents.isDestroyed=()=>this.destroyed;
      this.webContents.getOwnerBrowserWindow=()=>this;
      windows.set(this.id,this);focused=this;
    }
    static getFocusedWindow(){return focused;}
    static getAllWindows(){return [...windows.values()].filter(w=>!w.destroyed);}
    static fromId(id){return windows.get(id);}
    static fromWebContents(sender){return [...windows.values()].find(w=>w.webContents===sender);}
    show(){trace.push(['show',this.id]);} focus(){focused=this;this.emit('focus');}
    isFocused(){return focused===this;} isDestroyed(){return this.destroyed;}
    loadURL(url){this.url=url;this.webContents.emit('dom-ready');}
    openDevTools(){} setTitle(){}
    close(){const e={defaultPrevented:false,preventDefault(){this.defaultPrevented=true;}};
      this.emit('close',e);if(!e.defaultPrevented)this.destroy();}
    destroy(){if(this.destroyed)return;this.destroyed=true;trace.push(['destroy',this.id]);
      windows.delete(this.id);this.emit('closed');if(!windows.size)app.emit('window-all-closed');}
  }
  const ipcMain=new EventEmitter();
  ipcMain.handle=(key,handler)=>{ipcMain.on('invoke:'+key,handler);};
  ipcMain.removeHandler=key=>ipcMain.removeAllListeners('invoke:'+key);
  const config={get(key){return key==='startup-commands'?{}:key==='lang'?'en':undefined;},set(){},save(cb){cb?.();}};
  class Menu {attach(){trace.push(['menu']);}findItem(){return {};}popup(){}}
  class Localizer {get(key,args){return args?key+args.join(','):key;}}
  const constants={appName:'Abricotine',appVersion:'1.1.4',path:{userData:'/tmp',userConfig:'/tmp',documents:'/tmp',tmp:'/tmp/Abricotine',app:root,window:'window.html',icon:''}};
  const fileBoundary={isTextFile:()=>false,writeFile(data,file,callback){writes.push({data,file,callback});}};
  const uiNames=new Set(['abr-pane.js','cm-init.js','image-import.js','export-html.js','load-theme.js','md2html.js']);
  const dialogs={showMessageBoxSync:()=>choice,showSaveDialogSync:()=>undefined,showOpenDialogSync:()=>undefined};
  const electron={app,BrowserWindow,ipcMain,dialog:dialogs,shell:{openPath(){},openExternal(){}},clipboard:{},nativeImage:{},
    session:{defaultSession:{webRequest:{onHeadersReceived(){}}}}};
  function loader(boundWindow) {
    const cache=new Map();
    const ipcRenderer=new EventEmitter();
    if(boundWindow)rendererBuses.set(boundWindow.id,ipcRenderer);
    ipcRenderer.send=(key,...args)=>ipcMain.emit(key,{sender:boundWindow?.webContents},...args);
    ipcRenderer.invoke=async(key,...args)=>{
      const handler=ipcMain.listeners('invoke:'+key)[0];
      if(!handler)throw Error('no handler: '+key);
      return handler({sender:boundWindow?.webContents},...args);
    };
    const remote={app,getCurrentWindow:()=>boundWindow,require:p=>load(path.resolve(root,'app',p))};
    function load(filename) {
      filename=path.resolve(filename);
      if(!path.extname(filename))filename+='.js';
      if(cache.has(filename))return cache.get(filename).exports;
      if(filename.endsWith('.json'))return JSON.parse(fs.readFileSync(filename));
      const name=path.basename(filename);
      if(name==='abr-menu.js')return Menu;
      if(name==='config.js')return ()=>config;
      if(name==='constants.js')return constants;
      if(name==='localize.js')return Localizer;
      if(name==='files.js')return fileBoundary;
      if(name==='creator.js')return {create:async()=>{},reset:async()=>{},check:async()=>{}};
      if(uiNames.has(name))return function(){};
      const m={exports:{}};cache.set(filename,m);
      function localRequire(id) {
        if(id==='electron')return {...electron,ipcRenderer};
        if(id==='@electron/remote')return remote;
        if(id==='@electron/remote/main')return {initialize(){},enable(){}};
        if(id==='electron-window-state')return ()=>({manage(){},width:800,height:600});
        if(id==='parse-filepath')return p=>({...path.parse(p||''),basename:path.basename(p||''),dirname:path.dirname(p||''),absolute:path.resolve(p||'')});
        if(id==='chokidar')return {watch(){return new EventEmitter();}};
        if(id==='jquery')return function(){throw Error('full editor DOM is outside this host');};
        if(id==='creator.js'||id==='./creator.js')return {createDefaultDir(){}};
        if(id.startsWith('.'))return load(path.resolve(path.dirname(filename),id));
        if(Module.isBuiltin(id))return require(id);
        throw Error('unprovided boundary dependency: '+id+' from '+name);
      }
      localRequire.main={require:id=>load(path.resolve(root,'app',id))};
      const processBoundary=Object.create(process);
      Object.defineProperties(processBoundary,{platform:{value:platform},argv:{value:['node','abricotine']}});
      const context={require:localRequire,module:m,exports:m.exports,__filename:filename,__dirname:path.dirname(filename),
        console,process:processBoundary,Buffer,setTimeout,clearTimeout,setImmediate,clearImmediate,queueMicrotask};
      vm.runInNewContext('(function(require,module,exports,__filename,__dirname){'+fs.readFileSync(filename,'utf8')+'\n})',context,{filename})
        (localRequire,m,m.exports,filename,path.dirname(filename));
      if(name==='abr-application.js')m.exports=new Proxy(m.exports,{construct(Target,args){
        const instance=Reflect.construct(Target,args);abrApp=instance;return instance;}});
      return m.exports;
    }
    return {load,ipcRenderer};
  }
  const main=loader();
  const AbrApplication=main.load(path.join(root,'app/abr-application.js'));
  abrApp=new AbrApplication([]);
  function documentFor(win) {
    const renderer=loader(win);
    const AbrDocument=renderer.load(path.join(root,'app/renderer/abr-document.js'));
    const Dialogs=renderer.load(path.join(root,'app/dialogs.js'));
    const IpcClient=renderer.load(path.join(root,'app/renderer/ipc-client.js'));
    const doc=Object.create(AbrDocument.prototype);
    let dirty=true,data='first',watchClosed=0,watchRunning=true;
    Object.assign(doc,{path:'document.md',dialogs:new Dialogs(new Localizer(),win),
      isClean:()=>!dirty,getData:()=>data,setClean(){dirty=false;},setPath(p){doc.path=p;},updateWindowTitle(){},
      clear(){data='';dirty=false;},pauseWatcher(){watchRunning=false;},startWatcher(){watchRunning=true;},
      ipcClient:new IpcClient(),
      watcher:{close(){watchClosed++;watchRunning=false;}},
    });
    doc.dialogs.fileAccessDenied=()=>{trace.push(['write-error',win.id]);};
    return {doc,renderer,edit(value){data=value;dirty=true;},state:()=>({dirty,data,watchClosed,watchRunning})};
  }
  return {app,get abrApp(){return abrApp;},main,electron,BrowserWindow,windows,writes,trace,documentFor,
    choose(value){choice=value;},get quitCalls(){return quitCalls;},
    open(){abrApp.open();return focused;},
    emitIpc(sender,key,...args){ipcMain.emit(key,{sender:sender.webContents},...args);},
    loadIndex(){return main.load(path.join(root,'app/index.js'));},
  };
};
