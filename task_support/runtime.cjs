// Deterministic DOM and one-pixel rectangle canvas for production interaction tests.
// It deliberately does not emulate browser layout, curves, text, masks with holes or compositing.
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
class Element {
  constructor(tag, document) {
    this.tagName = tag.toUpperCase(); this.ownerDocument = document;
    this.children = []; this.parentNode = null; this.style = {}; this.attributes = {};
    this.listeners = new Map(); this.tabIndex = -1;
  }
  get firstChild() { return this.children[0] || null; }
  get childNodes() { return this.children; }
  get isConnected() { return this === this.ownerDocument.body || !!this.parentNode?.isConnected; }
  appendChild(n) { return this.insertBefore(n, null); }
  append(...nodes) { nodes.forEach(n => this.appendChild(n)); }
  insertBefore(n, ref) {
    if (n === ref) return n;
    if (n.parentNode) n.parentNode.removeChild(n);
    const i = ref == null ? this.children.length : this.children.indexOf(ref);
    if (i < 0) throw Error('unknown reference');
    this.children.splice(i, 0, n); n.parentNode = this; return n;
  }
  removeChild(n) {
    const i = this.children.indexOf(n); if (i < 0) throw Error('unknown child');
    this.children.splice(i, 1); n.parentNode = null; return n;
  }
  remove() { if (this.parentNode) this.parentNode.removeChild(this); }
  contains(n) { for (; n; n = n.parentNode) if (n === this) return true; return false; }
  setAttribute(k, v) { this.attributes[k] = String(v); if (k === 'tabindex') this.tabIndex = +v; }
  getAttribute(k) { return this.attributes[k] ?? null; }
  removeAttribute(k) { delete this.attributes[k]; }
  addEventListener(k, fn) { if (!this.listeners.has(k)) this.listeners.set(k, new Set()); this.listeners.get(k).add(fn); }
  removeEventListener(k, fn) { this.listeners.get(k)?.delete(fn); }
  dispatchEvent(e) {
    e.target ||= this; e.currentTarget = this;
    e.preventDefault ||= function () { this.defaultPrevented = true; };
    e.stopPropagation ||= function () { this.stopped = true; };
    for (const fn of [...(this.listeners.get(e.type) || [])]) {
      typeof fn === 'function' ? fn.call(this, e) : fn.handleEvent(e);
    }
    if (e.bubbles && !e.stopped) this.parentNode?.dispatchEvent(e);
    return !e.defaultPrevented;
  }
  focus() {
    const doc = this.ownerDocument, old = doc.activeElement;
    if (old === this) return;
    doc.activeElement = this;
    old?.dispatchEvent({type: 'blur', relatedTarget: this});
    old?.dispatchEvent({type: 'focusout', bubbles: true, relatedTarget: this});
    this.dispatchEvent({type: 'focus', relatedTarget: old});
    this.dispatchEvent({type: 'focusin', bubbles: true, relatedTarget: old});
  }
  blur() { if (this.ownerDocument.activeElement === this) this.ownerDocument.body.focus(); }
  getBoundingClientRect() { return this.rect || {left: 20, top: 30, right: 420, bottom: 330, width: 400, height: 300}; }
}
class RectContext {
  constructor() { this.m = [1,0,0,1,0,0]; this.globalAlpha = 1; this.pixel = 0; this.path = []; }
  setTransform(...m) { this.m = m; }
  clearRect() { this.pixel = 0; }
  beginPath() { this.path = []; }
  rect(...r) { this.path.push(r); }
  closePath() {}
  fill() { for (const r of this.path) this.fillRect(...r); }
  fillRect(x,y,w,h) {
    const [a,b,c,d,tx,ty] = this.m, det = a*d-b*c;
    if (!det) return;
    const u = (d*(-tx)-c*(-ty))/det, v = (-b*(-tx)+a*(-ty))/det;
    if (u >= x && u < x+w && v >= y && v < y+h && this.globalAlpha > 0) this.pixel = 255;
  }
  getImageData() { return {data: [0,0,0,this.pixel]}; }
}
function runtime() {
  const document = {};
  document.createElement = tag => {
    const e = new Element(tag, document);
    if (tag.toLowerCase() === 'canvas') {
      e.width = 400; e.height = 300; const ctx = new RectContext(); e.getContext = () => ctx;
    }
    return e;
  };
  document.body = document.createElement('body'); document.activeElement = document.body;
  document.documentElement = document.body;
  const window = new Element('window', document);
  const sandbox = {document, window, console, setTimeout, clearTimeout, setInterval, clearInterval};
  sandbox.getComputedStyle = () => ({paddingLeft:'0', paddingRight:'0', paddingTop:'0', paddingBottom:'0', borderLeftWidth:'0', borderTopWidth:'0', borderRightWidth:'0', borderBottomWidth:'0'});
  window.getComputedStyle = sandbox.getComputedStyle;
  const context = vm.createContext(sandbox);
  const root = path.resolve(__dirname, '..');
  const files = JSON.parse(fs.readFileSync(path.join(__dirname, 'sources.json')));
  for (const file of files) vm.runInContext(fs.readFileSync(path.join(root, file), 'utf8'), context, {filename:file});
  const optional = path.join(root, 'src/easeljs/ui/FocusBridge.js');
  if (fs.existsSync(optional)) vm.runInContext(fs.readFileSync(optional, 'utf8'), context, {filename:'FocusBridge.js'});
  const canvas = document.createElement('canvas'); document.body.appendChild(canvas);
  const stage = new context.createjs.Stage(canvas);
  return {createjs:context.createjs, document, window, canvas, stage, context};
}
module.exports = {runtime, Element, RectContext};
