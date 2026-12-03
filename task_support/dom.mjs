import {parseHTML, HTMLElement, SVGElement, Node, Event, CustomEvent} from '../vendor/dom.mjs';
export function createDOM() {
  const {document, window} = parseHTML('<!doctype html><html><head></head><body><main id="chart"></main></body></html>');
  Object.assign(globalThis, {document, window, HTMLElement, SVGElement, Node, Event, CustomEvent});
  Object.defineProperty(HTMLElement.prototype,'innerText',{get(){return this.textContent;},set(value){this.textContent=value;},configurable:true});
  for (const type of [HTMLElement, SVGElement]) {
    let proto = type.prototype, descriptor;
    while (proto && !(descriptor=Object.getOwnPropertyDescriptor(proto,'classList'))) proto=Object.getPrototypeOf(proto);
    Object.defineProperty(type.prototype,'classList',{get:descriptor.get,set(value){this.setAttribute('class',String(value));},configurable:true});
  }
  for (const [key,value] of Object.entries({scrollLeft:0,scrollTop:0,offsetWidth:1000,clientWidth:1000,offsetHeight:600,clientHeight:600,scrollWidth:3000})) {
    Object.defineProperty(HTMLElement.prototype,key,{value,writable:true,configurable:true});
  }
  const rect = function () {return {x:0,y:0,left:0,top:0,right:1000,bottom:600,width:1000,height:600};};
  HTMLElement.prototype.getBoundingClientRect = rect;
  SVGElement.prototype.getBoundingClientRect = rect;
  SVGElement.prototype.getBBox = function () {
    return {x:+this.getAttribute('x')||0,y:+this.getAttribute('y')||0,width:+this.getAttribute('width')||this.textContent.length*7,height:+this.getAttribute('height')||14};
  };
  HTMLElement.prototype.scrollTo = function ({left=this.scrollLeft||0,top=this.scrollTop||0}) {this.scrollLeft=left;this.scrollTop=top;};
  globalThis.requestAnimationFrame = callback => {queueMicrotask(callback);return 1;};
  globalThis.cancelAnimationFrame = () => {};
  return document;
}
