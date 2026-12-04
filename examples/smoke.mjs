import {Window} from '../testdata/dom-runtime/packages/happy-dom/lib/index.js';
import assert from 'node:assert/strict';

const win = new Window({url:'https://example.local/'});
for (const name of ['window','document','Node','Element','HTMLElement','HTMLDocument','Document','HTMLBodyElement','HTMLInputElement','HTMLButtonElement','HTMLAnchorElement','HTMLFormElement','Event','CustomEvent','KeyboardEvent','MouseEvent','ResizeObserver','IntersectionObserver','MutationObserver','getComputedStyle','requestAnimationFrame','cancelAnimationFrame','navigator']) {
 const value=name==='window'?win:name==='document'?win.document:typeof win[name]==='function'&&['getComputedStyle','requestAnimationFrame','cancelAnimationFrame'].includes(name)?win[name].bind(win):win[name];
 if(value!==undefined)Object.defineProperty(globalThis,name,{value,configurable:true,writable:true});
}

const {Modal, Dropdown, PopupSession} = await import('./bundle/entry.js');
const doc = win.document;
doc.body.innerHTML = `
 <div id="m1" class="modal" tabindex="-1"><div class="modal-dialog"><input id="i"></div></div>
 <div class="dropdown"><button id="b" data-bs-toggle="dropdown">m</button>
   <div class="dropdown-menu" id="menu"><button class="dropdown-item">x</button></div></div>`;
const m1 = doc.querySelector('#m1');
const modal = new Modal(m1,{backdrop:false});
const dd = new Dropdown(doc.querySelector('#b'));
const session = new PopupSession();
session.attach(modal,{parent:null});
session.attach(dd,{parent:modal});
modal.show(); dd.show();
assert.equal(m1.classList.contains('show') && dd.open, true);
doc.dispatchEvent(new win.KeyboardEvent('keydown',{code:'Escape',bubbles:true,cancelable:true}));
assert.equal(dd.open, false);
assert.equal(m1.classList.contains('show'), true);
doc.dispatchEvent(new win.KeyboardEvent('keydown',{code:'Escape',bubbles:true,cancelable:true}));
assert.equal(m1.classList.contains('show'), false);
session.dispose();
await win.happyDOM.abort();
console.log('BUNDLE_SMOKE_OK');
