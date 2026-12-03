'use strict';
// Small DOM fixture for the selectors and events used by the production wizard.
// This is not a browser layout or native HTML constraint-validation engine.
class Classes{
 constructor(){this.items=new Set();}
 add(...xs){xs.forEach(x=>this.items.add(x));}
 remove(...xs){xs.forEach(x=>this.items.delete(x));}
 contains(x){return this.items.has(x);}
 toggle(x,on){if(on===undefined)on=!this.contains(x);on?this.add(x):this.remove(x);return on;}
}
function simple(el,s){
 const tag=s.match(/^[a-zA-Z]+/);if(tag&&el.tagName!==tag[0].toUpperCase())return false;
 for(const m of s.matchAll(/\.([\w-]+)/g))if(!el.classList.contains(m[1]))return false;
 const id=s.match(/#([\w-]+)/);if(id&&el.id!==id[1])return false;
 for(const m of s.matchAll(/\[([\w-]+)(?:=["']?([^\]"']+)["']?)?\]/g)){
  if(!el.hasAttribute(m[1])||(m[2]!==undefined&&el.getAttribute(m[1])!==m[2]))return false;
 }
 return true;
}
function matches(el,selector){
 return selector.split(',').some(part=>{const terms=part.trim().split(/\s+/);if(!simple(el,terms.pop()))return false;let p=el.parentNode;while(terms.length){const term=terms.pop();while(p&&!simple(p,term))p=p.parentNode;if(!p)return false;p=p.parentNode;}return true;});
}
class Element{
 constructor(tag){this.tagName=tag.toUpperCase();this.children=[];this.parentNode=null;this.classList=new Classes();this.attrs=new Map();this.style={setProperty(k,v){this[k]=v;}};this.listeners=new Map();this.value='';this.defaultValue='';this.required=false;this.type='text';this.checked=false;this.textContent='';}
 get id(){return this.getAttribute('id')||'';}set id(v){this.setAttribute('id',v);}
 get name(){return this.getAttribute('name')||'';}set name(v){this.setAttribute('name',v);}
 get disabled(){return this.hasAttribute('disabled');}set disabled(v){this.toggleAttribute('disabled',v);}
 get hidden(){return this.hasAttribute('hidden');}set hidden(v){this.toggleAttribute('hidden',v);}
 setAttribute(k,v){this.attrs.set(k,String(v));if(k==='class'){this.classList=new Classes();this.classList.add(...String(v).split(/\s+/));}if(k==='required')this.required=true;}
 getAttribute(k){return this.attrs.has(k)?this.attrs.get(k):null;}
 hasAttribute(k){return this.attrs.has(k);}
 removeAttribute(k){this.attrs.delete(k);if(k==='required')this.required=false;}
 toggleAttribute(k,on){if(on===undefined)on=!this.hasAttribute(k);on?this.setAttribute(k,''):this.removeAttribute(k);return on;}
 appendChild(el){el.remove();this.children.push(el);el.parentNode=this;return el;}
 append(...els){els.forEach(el=>this.appendChild(el));}
 prepend(el){el.remove();this.children.unshift(el);el.parentNode=this;}
 remove(){if(this.parentNode){const p=this.parentNode;p.children.splice(p.children.indexOf(this),1);this.parentNode=null;}}
 querySelectorAll(sel){const out=[];for(const ch of this.children){if(matches(ch,sel))out.push(ch);out.push(...ch.querySelectorAll(sel));}return out;}
 querySelector(sel){return this.querySelectorAll(sel)[0]||null;}
 matches(sel){return matches(this,sel);}
 closest(sel){for(let el=this;el;el=el.parentNode)if(matches(el,sel))return el;return null;}
 addEventListener(type,fn){if(!this.listeners.has(type))this.listeners.set(type,[]);this.listeners.get(type).push(fn);}
 removeEventListener(type,fn){const a=this.listeners.get(type)||[];const i=a.indexOf(fn);if(i>=0)a.splice(i,1);}
 dispatchEvent(e){if(!e.target)Object.defineProperty(e,'target',{value:this,configurable:true});for(const fn of [...(this.listeners.get(e.type)||[])])fn(e);if(e.bubbles&&!e.cancelBubble&&this.parentNode)this.parentNode.dispatchEvent(e);return !e.defaultPrevented;}
 checkValidity(){return !this.required||this.value.trim()!=='';}
 focus(){}
}
class HTMLInputElement extends Element{constructor(){super('input');}}
class HTMLTextAreaElement extends Element{constructor(){super('textarea');}}
class HTMLSelectElement extends Element{constructor(){super('select');}}
function install(){
 const document=new Element('document');document.createElement=tag=>tag==='input'?new HTMLInputElement():tag==='textarea'?new HTMLTextAreaElement():tag==='select'?new HTMLSelectElement():new Element(tag);
 Object.assign(global,{document,Element,HTMLElement:Element,HTMLInputElement,HTMLTextAreaElement,HTMLSelectElement});return document;
}
function create(steps=[{id:'one',fields:[{id:'first',required:true}]},{id:'two',fields:[{id:'second',required:true}]},{id:'three',fields:[]}],document=global.document||install()){
 const root=document.createElement('form');root.classList.add('wizard');const content=document.createElement('div');content.classList.add('wizard-content');root.append(content);document.append(root);const fields={};
 for(const step of steps){const el=document.createElement('section');el.classList.add('wizard-step');el.setAttribute('data-id',step.id);content.append(el);for(const f of step.fields||[]){const input=document.createElement(f.tag||'input');input.setAttribute('data-field-id',f.id);input.id=f.id;input.name=f.name||f.id;input.required=!!f.required;input.value=input.defaultValue=f.value||'';el.append(input);fields[f.id]=input;}}
 return {root,content,fields,document,button(kind){return root.querySelector('.wizard-buttons .'+kind);},async click(el){el.dispatchEvent(new Event('click',{bubbles:true,cancelable:true}));await new Promise(resolve=>setImmediate(resolve));}};
}
module.exports={install,create,Element};
