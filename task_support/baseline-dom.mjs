import assert from 'node:assert/strict';
import http from 'node:http';import https from 'node:https';
let networkAttempts=0;for(const api of [http,https])for(const method of ['request','get'])api[method]=()=>{networkAttempts++;throw Error('network access outside component baseline');};
import {Window} from '../testdata/dom-runtime/packages/happy-dom/lib/index.js';
const win=new Window({url:'https://component.local/'});
for(const name of ['window','document','Node','Element','HTMLElement','HTMLDocument','Document','HTMLBodyElement','HTMLInputElement','HTMLButtonElement','HTMLAnchorElement','HTMLFormElement','Event','CustomEvent','KeyboardEvent','MouseEvent','ResizeObserver','IntersectionObserver','MutationObserver','getComputedStyle','requestAnimationFrame','cancelAnimationFrame','navigator']) {
 const value=name==='window'?win:name==='document'?win.document:typeof win[name]==='function'&&['getComputedStyle','requestAnimationFrame','cancelAnimationFrame'].includes(name)?win[name].bind(win):win[name];
 if(value!==undefined)Object.defineProperty(globalThis,name,{value,configurable:true,writable:true});
}
document.body.innerHTML='<button id="opener">open</button><div id="one" class="modal" tabindex="-1"><div class="modal-dialog"><input><div class="dropdown"><button id="toggle" data-bs-toggle="dropdown">menu</button><div class="dropdown-menu"><button class="dropdown-item">item</button></div></div></div></div><div id="two" class="modal" tabindex="-1"><div class="modal-dialog"><button>confirm</button></div></div>';
const {default:Modal}=await import('../src/components/modal.ts');
const {default:Dropdown}=await import('../src/components/dropdown.ts');
const {popupContainer}=await import('../src/util/popupContainer.ts');
const {overlay}=await import('../src/util/backdrop.ts');
const one=document.querySelector('#one'),two=document.querySelector('#two');
const a=new Modal(one,{backdrop:false}),b=new Modal(two,{backdrop:false});
let n=0;const check=(v,message)=>{assert.ok(v,message);n++},tick=()=>new Promise(r=>setTimeout(r,80));
a.show();await tick();check(one.classList.contains('show'),'first modal open');
b.show();await tick();check(!one.classList.contains('show')&&two.classList.contains('show'),'second modal replaces first');
b.hide();await tick();check(!two.classList.contains('show'),'hide allowed');
a.show();await tick();const d=new Dropdown(document.querySelector('#toggle'));d.show();check(d.open&&d.menu.classList.contains('show'),'dropdown show');d.hide();check(!d.open,'dropdown hide');
check(popupContainer.ownerDocument===document&&overlay.ownerDocument===document,'module singleton document');
d.dispose();a.hide();await tick();b.show();await tick();const veto=e=>e.preventDefault();two.addEventListener('hide.bs.modal',veto);b.hide();check(two.classList.contains('show'),'hide veto preserved');two.removeEventListener('hide.bs.modal',veto);
await win.happyDOM.abort();check(networkAttempts===0,'component baseline used no network or HTTPS fixture');
console.log('NETWORK_REQUESTS '+networkAttempts);
console.log('BASELINE_OK assertions='+n);console.log('GAP_WITNESS modal-replaces-parent; singleton-popup-document; no-PopupSession');
