import {JSDOM} from 'jsdom';
import './register.mjs';
export async function createConsole(){
 const dom=new JSDOM('<!doctype html><div id="console"><div class="eruda-logs-space"><div class="eruda-logs"></div></div><div class="eruda-fake-logs"></div></div>',{url:'https://local.invalid/',pretendToBeVisual:true});
 for(const name of ['window','document','navigator','HTMLElement','Element','Node','getComputedStyle','requestAnimationFrame','cancelAnimationFrame'])Object.defineProperty(globalThis,name,{value:typeof dom.window[name]==='function'&&['getComputedStyle','requestAnimationFrame','cancelAnimationFrame'].includes(name)?dom.window[name].bind(dom.window):dom.window[name],configurable:true,writable:true});
 dom.window.matchMedia=query=>({media:query,matches:false,addListener(){},removeListener(){},addEventListener(){},removeEventListener(){}});
 const [{default:Logger},util]=await Promise.all([import('../src/Console/Logger.js'),import('../src/lib/util.js')]);
 const element=document.querySelector('#console');
 // jsdom has no layout; deterministic dimensions only drive the actual viewport algorithm.
 for(const [name,value]of Object.entries({clientWidth:320,offsetWidth:320,offsetHeight:80}))Object.defineProperty(element,name,{get:()=>value,configurable:true});
 Object.defineProperty(dom.window.HTMLElement.prototype,'offsetParent',{get(){return this.parentElement;},configurable:true});
 const logger=new Logger(util.$(element));
 return {dom,logger,element,util,close(){logger.silentClear();dom.window.close();}};
}
