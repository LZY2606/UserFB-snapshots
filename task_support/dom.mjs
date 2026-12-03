import {parseHTML,HTMLElement,SVGElement,Node,Event,CustomEvent} from '../vendor/dom.mjs';
export function createDOM() {
  const {document,window}=parseHTML('<!doctype html><html><body><main id="tree"></main></body></html>');
  const frames=new Map(),resizeObservers=[];let nextFrame=1;
  const requestAnimationFrame=callback=>{const id=nextFrame++;frames.set(id,callback);return id;};
  const cancelAnimationFrame=id=>frames.delete(id);
  class ResizeObserver {
    constructor(callback){this.callback=callback;this.targets=new Set();resizeObservers.push(this);}
    observe(target){this.targets.add(target);}
    unobserve(target){this.targets.delete(target);}
    disconnect(){this.targets.clear();}
    deliver(target,height){this.callback([{target,contentRect:{height}}],this);}
  }
  Object.assign(globalThis,{document,window,HTMLElement,SVGElement,Node,Event,CustomEvent,ResizeObserver,requestAnimationFrame,cancelAnimationFrame});
  Object.assign(window,{ResizeObserver,requestAnimationFrame,cancelAnimationFrame,getComputedStyle:()=>({marginTop:'0px',marginBottom:'0px',borderCollapse:'collapse',borderSpacing:'0px'})});
  for(const [key,value] of Object.entries({scrollTop:0,scrollLeft:0,clientHeight:60,offsetHeight:60,clientWidth:300,offsetWidth:300}))
    Object.defineProperty(HTMLElement.prototype,key,{value,writable:true,configurable:true});
  HTMLElement.prototype.getBoundingClientRect=function(){const height=Number(this.getAttribute('data-height'))||20;return {x:0,y:0,top:0,left:0,width:300,height,bottom:height,right:300};};
  HTMLElement.prototype.scrollTo=function({top=this.scrollTop,left=this.scrollLeft}){this.scrollTop=top;this.scrollLeft=left;};
  return {document,window,resizeObservers,pendingFrames:()=>frames.size,flushFrame(){const ready=[...frames.values()];frames.clear();for(const callback of ready)callback(16);return ready.length;}};
}
