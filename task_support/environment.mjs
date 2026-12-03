import './register.mjs';
import http from 'node:http';
import https from 'node:https';
export let networkAttempts=0;
const rejectNetwork=()=>{networkAttempts++;throw new Error('editor test attempted external network');};
for(const api of [http,https])for(const method of ['request','get'])api[method]=rejectNetwork;
globalThis.fetch=rejectNetwork;
const {Window}=await import('happy-dom');
export const window=new Window({url:'https://editor.local/'});
for(const name of ['document','Node','NodeFilter','Element','HTMLElement','HTMLDocument','Document','HTMLInputElement','HTMLTextAreaElement','HTMLFormElement','Event','CustomEvent','InputEvent','KeyboardEvent','MouseEvent','File','Blob','DOMParser','MutationObserver','ResizeObserver','IntersectionObserver','navigator','customElements','getComputedStyle','requestAnimationFrame','cancelAnimationFrame']){
 const value=['getComputedStyle','requestAnimationFrame','cancelAnimationFrame'].includes(name)?window[name].bind(window):window[name];
 if(value!==undefined)Object.defineProperty(globalThis,name,{value,writable:true,configurable:true});
}
Object.defineProperty(globalThis,'window',{value:window,writable:true,configurable:true});
export const {default:Trix}=await import('../src/trix/trix.js');
await new Promise(resolve=>setTimeout(resolve,0));
export async function createEditor(){
 const element=document.createElement('trix-editor');
 const ready=new Promise(resolve=>element.addEventListener('trix-initialize',resolve,{once:true}));
 document.body.append(element);await ready;
 return element;
}
export async function closeEnvironment(){await window.happyDOM.close();}
