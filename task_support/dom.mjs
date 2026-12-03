import {parseHTML} from './vendor/linkedom.mjs';
export function setup(html='<div></div>'){
 const {window,document}=parseHTML('<!doctype html><html><body>'+html+'</body></html>');
 Object.defineProperty(window.HTMLElement.prototype,'draggable',{configurable:true,get(){return this.getAttribute('draggable')==='true';},set(v){this.setAttribute('draggable',String(v));}});
 Object.defineProperty(document,'styleSheets',{value:[]});
 const geometry=new WeakMap();
 window.getComputedStyle=el=>new Proxy(el.style,{get:(style,key)=>key==='getPropertyValue'?k=>style.getPropertyValue(k):style[key]||({'display':'block','position':'static','overflow':'visible','transform':'none','direction':'ltr','paddingLeft':'0','paddingRight':'0','paddingTop':'0','paddingBottom':'0','marginLeft':'0','marginRight':'0','marginTop':'0','marginBottom':'0','borderTopWidth':'0','borderLeftWidth':'0'}[key]??'')});
 const ranges=[];window.getSelection=()=>({get rangeCount(){return ranges.length;},addRange(r){ranges.push(r);},removeAllRanges(){ranges.length=0;}});
 window.innerWidth=1200;window.innerHeight=800;window.scrollX=window.scrollY=0;
 window.CustomEvent=window.CustomEvent||class extends window.Event{constructor(t,o={}){super(t,o);this.detail=o.detail;}};
 globalThis.window=window;globalThis.document=document;globalThis.HTMLElement=window.HTMLElement;globalThis.Element=window.Element;globalThis.CustomEvent=window.CustomEvent;
 globalThis.getComputedStyle=window.getComputedStyle;
 function rect(el,x,y,width,height){
  const r={x,y,width,height,top:y,left:x,right:x+width,bottom:y+height};geometry.set(el,r);el.getBoundingClientRect=()=>({...r});
  for(const [key,val]of Object.entries({offsetWidth:width,offsetHeight:height,clientWidth:width,clientHeight:height,scrollWidth:width,scrollHeight:height,offsetTop:y,offsetLeft:x}))Object.defineProperty(el,key,{value:val,configurable:true});return el;
 }
 rect(document.documentElement,0,0,1200,800);rect(document.body,0,0,1200,800);
 document.elementFromPoint=(x,y)=>Array.from(document.querySelectorAll('*')).reverse().find(el=>{const r=geometry.get(el);return r&&x>=r.left&&x<r.right&&y>=r.top&&y<r.bottom;})||document.body;
 function event(type,props={},target=document){const e=new window.Event(type,{bubbles:true,cancelable:true});for(const[k,v]of Object.entries(props))Object.defineProperty(e,k,{value:v,configurable:true});target.dispatchEvent(e);return e;}
 return {window,document,rect,event};
}
