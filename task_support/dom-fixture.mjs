// Minimal deterministic fixture for the production selection and list-order APIs.
// This fixture does not emulate browser geometry or native touch scrolling.
export class Element {
  constructor(name = 'div') {
    this.nodeType = 1; this.nodeName = this.tagName = name.toUpperCase();
    this.children = []; this.style = {}; this.attrs = {}; this.listeners = new Map();
    this.ownerDocument = globalThis.document; this.parentNode = null;
    const classes = new Set();
    this.classList = {add: x => classes.add(x), remove: x => classes.delete(x), contains: x => classes.has(x)};
  }
  get firstElementChild() {return this.children[0] || null;}
  get lastElementChild() {return this.children.at(-1) || null;}
  get previousElementSibling() {return this.parentNode?.children[this.parentNode.children.indexOf(this) - 1] || null;}
  get nextElementSibling() {return this.parentNode?.children[this.parentNode.children.indexOf(this) + 1] || null;}
  get previousSibling() {return this.previousElementSibling;}
  get nextSibling() {return this.nextElementSibling;}
  get childNodes() {return this.children;}
  get lastChild() {return this.lastElementChild;}
  appendChild(child) {child.parentNode?.removeChild(child); this.children.push(child); child.parentNode = this; return child;}
  removeChild(child) {this.children.splice(this.children.indexOf(child), 1); child.parentNode = null; return child;}
  insertBefore(child, anchor) {child.parentNode?.removeChild(child); const i = this.children.indexOf(anchor); this.children.splice(i < 0 ? this.children.length : i, 0, child); child.parentNode = this; return child;}
  contains(child) {return child === this || this.children.some(x => x.contains(child));}
  matches(selector) {return selector === '*' || selector.toLowerCase() === this.tagName.toLowerCase();}
  setAttribute(key, value) {this.attrs[key] = String(value);}
  getAttribute(key) {return this.attrs[key] ?? null;}
  removeAttribute(key) {delete this.attrs[key];}
  getElementsByTagName(tag) {return this.children.flatMap(child => [...(tag === '*' || child.tagName.toLowerCase() === tag.toLowerCase() ? [child] : []), ...child.getElementsByTagName(tag)]);}
  querySelectorAll(selector) {return this.getElementsByTagName('*').filter(x => selector.startsWith('.') ? x.classList.contains(selector.slice(1)) : x.matches(selector));}
  addEventListener(name, fn) {if (!this.listeners.has(name)) this.listeners.set(name, new Set()); this.listeners.get(name).add(fn);}
  removeEventListener(name, fn) {this.listeners.get(name)?.delete(fn);}
  dispatchEvent(event) {for (const fn of this.listeners.get(event.type) || []) typeof fn === 'function' ? fn(event) : fn.handleEvent(event); return true;}
  getBoundingClientRect() {const y = (this.parentNode?.children.indexOf(this) || 0) * 40; return {top:y,bottom:y+40,left:0,right:240,width:240,height:40};}
}
const document = new Element('document');
globalThis.document = document;
document.nodeType = 9; document.ownerDocument = document;
document.createElement = name => new Element(name);
document.documentElement = document.appendChild(new Element('html'));
document.body = document.documentElement.appendChild(new Element('body'));
document.scrollingElement = document.documentElement;
globalThis.window = {document, devicePixelRatio: 1, parseInt, navigator: {userAgent: 'deterministic-dom-fixture'}, getComputedStyle: el => ({display: 'block', ...el.style}), addEventListener() {}, removeEventListener() {}};
globalThis.CustomEvent = class {constructor(type, options) {this.type = type; Object.assign(this, options);} };
window.CustomEvent = CustomEvent;
Object.defineProperty(globalThis, 'navigator', {value: window.navigator, configurable: true});
