'use strict';
// A small deterministic geometry/event fixture. It does not solve layouts.
exports.createDOM = function () {
 const elements = [];
 class Element {
  constructor(tag) {
   this.tagName = tag.toUpperCase(); this.children = []; this.parentNode = null;
   this.style = {}; this.id = ''; this._classes = new Set(); this.listeners = new Map();
   this.classList = {add: (...s) => s.forEach(x => this._classes.add(x)),
    remove: (...s) => s.forEach(x => this._classes.delete(x)), contains: x => this._classes.has(x)};
   elements.push(this);
  }
  appendChild(node) {if (node.parentNode) node.parentNode.removeChild(node); this.children.push(node); node.parentNode=this; return node}
  removeChild(node) {const i=this.children.indexOf(node); if(i<0) throw Error('missing child'); this.children.splice(i,1);node.parentNode=null;return node}
  insertBefore(node,ref) {if(ref==null) return this.appendChild(node);if(node.parentNode)node.parentNode.removeChild(node);const i=this.children.indexOf(ref);if(i<0)throw Error('missing reference');this.children.splice(i,0,node);node.parentNode=this;return node}
  addEventListener(type, fn) {if(!this.listeners.has(type))this.listeners.set(type,new Set());this.listeners.get(type).add(fn)}
  removeEventListener(type,fn) {this.listeners.get(type)?.delete(fn)}
  dispatchEvent(event) {event.target ??= this; event.currentTarget=this;event.preventDefault ??= ()=>{};event.stopPropagation ??= ()=>{};for(const fn of [...(this.listeners.get(event.type)||[])])fn(event);return true}
  setAttribute(k,v) {this[k]=String(v)}
  getAttribute(k) {return this[k]??null}
  get childNodes() {return this.children}
  get firstChild() {return this.children[0]||null}
  get lastChild() {return this.children.at(-1)||null}
  get className() {return [...this._classes].join(' ')}
  set className(v) {this._classes=new Set(v.split(/\s+/).filter(Boolean))}
  get clientWidth() {if(this.style.display==='none')return 0;const v=parseFloat(this.style.width);if(Number.isFinite(v))return v;return this._classes.has('splitbar-vertical')?5:0}
  get clientHeight() {if(this.style.display==='none')return 0;const v=parseFloat(this.style.height);if(Number.isFinite(v))return v;if(this._classes.has('splitbar-horizontal'))return 5;if(this._classes.has('tab-handle-list-container')||this._classes.has('panel-titlebar'))return 20;return 0}
  get offsetLeft(){return parseFloat(this.style.left)||0}
  get offsetTop(){return parseFloat(this.style.top)||0}
  get offsetWidth(){return this.clientWidth}
  get offsetHeight(){return this.clientHeight}
  set innerHTML(value) {this._html=value;for(const c of this.children)c.parentNode=null;this.children=[]}
  get innerHTML(){return this._html||''}
 }
 const body = new Element('body');
 const document = {body,createElement:tag=>new Element(tag),getElementById:id=>elements.find(e=>e.id===id)||null};
 const window = new Element('window');window.document=document;window.setTimeout=setTimeout;window.clearTimeout=clearTimeout;
 return {document,window,Element};
};
