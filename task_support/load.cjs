'use strict';
const fs=require('node:fs'),path=require('node:path'),vm=require('node:vm');
const domino=require('../vendor/domino');
const root=path.resolve(__dirname,'..');
module.exports=function load(){
 const window=domino.createWindow('<!doctype html><html><body><div id="outer"><div id="inner"></div></div></body></html>');
 window.PointerEvent=function PointerEvent(){};
 const files=['src/utils.js','src/input.js',...fs.readdirSync(path.join(root,'src/input')).filter(x=>x.endsWith('.js')).sort().map(x=>'src/input/'+x),'src/touchaction.js','src/recognizer.js',...fs.readdirSync(path.join(root,'src/recognizers')).filter(x=>x.endsWith('.js')).sort().map(x=>'src/recognizers/'+x),'src/hammer.js','src/manager.js','src/expose.js'];
 const code=fs.readFileSync(path.join(root,'src/hammer.prefix.js'),'utf8')+'\n'+files.map(f=>fs.readFileSync(path.join(root,f),'utf8')).join('\n')+'\n'+fs.readFileSync(path.join(root,'src/hammer.suffix.js'),'utf8');
 const sandbox={window,document:window.document,navigator:window.navigator,console,setTimeout,clearTimeout,module:{exports:{}}};
 vm.runInNewContext(code,sandbox,{filename:'hammer-source.js'});
 function pointer(target,type,id,x,y=0){
  const ev=window.document.createEvent('Event');ev.initEvent(type,true,true);
  Object.assign(ev,{pointerId:id,pointerType:'touch',button:0,buttons:type==='pointerup'?0:1,clientX:x,clientY:y});target.dispatchEvent(ev);return ev;
 }
 return {Hammer:sandbox.module.exports,window,pointer,files};
};
