// A non-rendering DOM shell for constructing the real Widget/Menu classes.
// It does not implement geometry, native events, or browser layout.
class Element {
  constructor(tag = 'div') {
    this.tagName = tag.toUpperCase(); this.children = []; this.style = {};
    this.dataset = {}; this.attributes = {}; this.parentNode = null;
    const classes = new Set();
    this.classList = {add: (...xs) => xs.forEach(x => classes.add(x)), remove: (...xs) => xs.forEach(x => classes.delete(x)), contains: x => classes.has(x), toggle(x, force) {const on=force===undefined?!classes.has(x):force;on?classes.add(x):classes.delete(x);return on;}};
  }
  appendChild(child) {if(child.parentNode)child.parentNode.removeChild(child);this.children.push(child);child.parentNode=this;return child;}
  removeChild(child) {const i=this.children.indexOf(child);if(i>=0)this.children.splice(i,1);child.parentNode=null;return child;}
  setAttribute(key,value) {this.attributes[key]=String(value);}
  getAttribute(key) {return this.attributes[key]??null;}
  removeAttribute(key) {delete this.attributes[key];}
  hasAttribute(key) {return key in this.attributes;}
  matches() {return false;}
  querySelector() {return null;}
  querySelectorAll() {return [];}
  addEventListener() {}
  removeEventListener() {}
}
const document = {createElement: tag => new Element(tag),createTextNode: text=>({textContent:text}),body:new Element('body'),documentElement:new Element('html'),addEventListener(){},removeEventListener(){}};
module.exports = {Element, HTMLElement:Element, document, navigator:{platform:'Linux',userAgent:'StateHarness'},setTimeout,clearTimeout,setImmediate,clearImmediate,requestAnimationFrame:fn=>setTimeout(fn,0),cancelAnimationFrame:clearTimeout};
