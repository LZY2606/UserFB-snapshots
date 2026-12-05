import {parseHTML} from 'linkedom';
export function host(){
 const {window}=parseHTML('<!doctype html><html><head><script></script></head><body><div id="main"></div><div id="draft"></div></body></html>');
 globalThis.window=window;globalThis.document=window.document;
 Object.defineProperty(globalThis,'navigator',{value:{userAgent:'offline DOM'},configurable:true});
 // LinkeDOM implements real DOM trees/selectors/mutation, not browser layout.
 // These host geometry methods enable production calls without claiming
 // pixel layout, hit testing, native focus or pointer dispatch coverage.
 window.HTMLElement.prototype.getBoundingClientRect=function(){return {x:0,y:0,top:0,left:0,right:100,bottom:30,width:100,height:30}};
 for(const name of ['offsetWidth','offsetHeight','offsetLeft','offsetTop'])
  Object.defineProperty(window.HTMLElement.prototype,name,{get(){return name==='offsetWidth'?100:name==='offsetHeight'?30:0},configurable:true});
 Object.defineProperty(window.HTMLElement.prototype,'offsetParent',{get(){let p=this.parentElement;while(p && !['rhs','lhs','map-canvas'].includes(p.className))p=p.parentElement;return p||this.parentElement},configurable:true});
 window.HTMLElement.prototype.scrollIntoView=function(){};
 window.HTMLElement.prototype.scrollIntoViewIfNeeded=function(){};
 window.HTMLElement.prototype.scrollTo=function(x,y){this.scrollLeft=x;this.scrollTop=y};
 // Browsers expose lowercase SVG tagName; LinkeDOM 0.18 uppercases it.
 Object.defineProperty(window.SVGElement.prototype,'tagName',{get(){return this.localName},configurable:true});
 return window;
}
