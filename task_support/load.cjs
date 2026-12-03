'use strict';
const fs=require('node:fs'),path=require('node:path'),vm=require('node:vm');
const domino=require('../vendor/domino');
const root=path.resolve(__dirname,'..');
module.exports=async function load(){
 const window=domino.createWindow('<!doctype html><html><body><input id="editor"></body></html>');
 const context=vm.createContext({console,setTimeout,clearTimeout});
 const cache=new Map();
 function moduleAt(file){
  file=path.resolve(file);if(!path.extname(file))file+='.js';
  if(cache.has(file))return cache.get(file);
  const mod=new vm.SourceTextModule(fs.readFileSync(file,'utf8'),{context,identifier:file});cache.set(file,mod);return mod;
 }
 const entry=moduleAt(path.join(root,'index.js'));
 await entry.link((specifier,ref)=>moduleAt(path.resolve(path.dirname(ref.identifier),specifier)));
 await entry.evaluate();
 const api=entry.namespace.default;
 const keyboard=new api.Keyboard(window,window.document,'Linux','DOM replay');
 keyboard.setLocale(api.getLocale('us'));
 function event(type,keyCode,extra={}){
  const ev=window.document.createEvent('Event');ev.initEvent(type,true,true);Object.assign(ev,{keyCode,...extra});window.document.dispatchEvent(ev);return ev;
 }
 return {keyboard,window,event,api};
};
