// Fixed DOM/event host only. No WinBox algorithm or method is replaced.
import {createRequire} from 'node:module';
import {fileURLToPath} from 'node:url';
const require=createRequire(import.meta.url);
const {JSDOM}=require(fileURLToPath(new URL('../.task-build/dom-runtime/node_modules/jsdom',import.meta.url)));
export function createHost(){
 const main=new JSDOM('<!doctype html><html><head></head><body><iframe id="other"></iframe></body></html>',{url:'https://winbox.test/',pretendToBeVisual:true});
 const document=main.window.document, otherDocument=document.querySelector('iframe').contentDocument;
 function setViewport(doc,width,height){
  for(const [key,value] of Object.entries({clientWidth:width,clientHeight:height}))Object.defineProperty(doc.documentElement,key,{configurable:true,value});
  for(const [key,value] of Object.entries({innerWidth:width,innerHeight:height}))Object.defineProperty(doc.defaultView,key,{configurable:true,value});
 }
 setViewport(document,1280,800);setViewport(otherDocument,640,480);
 for(const key of ['window','document','HTMLElement','Event','MouseEvent','KeyboardEvent','CustomEvent'])globalThis[key]=key==='window'?main.window:key==='document'?document:main.window[key];
 // Geometry is the explicit viewport/WinBox numeric CSS state, not native layout.
 return {window:main.window,document,otherDocument,setViewport,close(){main.window.close();}};
}
