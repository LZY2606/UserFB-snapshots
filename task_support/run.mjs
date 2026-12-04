import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { registerHooks } from 'node:module';
import { Window } from './node_modules/happy-dom/lib/index.js';
import http from 'node:http';
import https from 'node:https';
import net from 'node:net';
import tls from 'node:tls';
let networkCalls=0;
const blocked=()=>{networkCalls++;throw Error('Network disabled for local DOM checks');};
http.request=https.request=net.connect=net.createConnection=tls.connect=blocked;
const mode=process.argv[2];
if (!['baseline','target'].includes(mode)) throw Error('Use baseline or target');
const root=path.resolve(import.meta.dirname,'..');
const target=path.join(root,'tests/table-fill.js');
if (mode==='target' && (!fs.existsSync(target) || !fs.readFileSync(target,'utf8').trim())) throw Error('Missing or empty tests/table-fill.js');
registerHooks({load(url,context,nextLoad) {
  if (/\/src\/langs\/(?!index\.js)[^/]+\.js$/.test(url)) return {format:'module',shortCircuit:true,source:'const module={exports:{}};\n'+fs.readFileSync(fileURLToPath(url),'utf8')+'\nexport default module.exports;'};
  return nextLoad(url,context);
}, resolve(specifier,context,nextResolve) {
  try { return nextResolve(specifier,context); } catch (error) {
    if (!specifier.startsWith('.')) throw error;
    const base=fileURLToPath(new URL(specifier,context.parentURL));
    const candidate=[base+'.js',path.join(base,'index.js')].find(p=>fs.existsSync(p));
    if (!candidate) throw error;
    return nextResolve(pathToFileURL(candidate).href,context);
  }
}});
const window=new Window({url:'http://localhost/'});
// Fixed viewport only; no layout or native IME implementation is simulated.
window.visualViewport=Object.assign(new window.EventTarget(),{height:800,width:1200,offsetTop:0,offsetLeft:0,scale:1});
for (const key of ['window','document','navigator','Node','NodeFilter','Element','HTMLElement','HTMLTableElement','HTMLTableCellElement','HTMLDivElement','HTMLInputElement','HTMLTextAreaElement','DOMParser','XMLHttpRequest','MutationObserver','ResizeObserver','InputEvent','CompositionEvent','KeyboardEvent','MouseEvent','Event','Range','Selection','getComputedStyle']) {
  const value=key==='window'?window:window[key];
  Object.defineProperty(globalThis,key,{value:typeof value==='function' && key==='getComputedStyle'?value.bind(window):value,configurable:true,writable:true});
}
globalThis.self=window;
let assertions=0;
const assert={
  ok(value,message='expected truthy') { assertions++; if(!value) throw Error(message); },
  equal(actual,expected,message='equality') { assertions++; if(!Object.is(actual,expected)) throw Error(`${message}: ${JSON.stringify(actual)} != ${JSON.stringify(expected)}`); },
  deepEqual(actual,expected,message='deep equality') { assertions++; if(JSON.stringify(actual)!==JSON.stringify(expected)) throw Error(`${message}: ${JSON.stringify(actual)} != ${JSON.stringify(expected)}`); }
};
try {
  const {default:suneditor,plugins}=await import('../src/suneditor.js');
  const create=(options={})=>{
    const host=document.createElement('textarea');document.body.append(host);
    return suneditor.create(host,{plugins:[plugins.table],buttonList:[['undo','redo','table']],height:'200px',historyStackDelayTime:20,...options});
  };
  const {default:baseline}=await import('./baseline.js');
  const observations=await baseline({assert,create});
  const groups={};
  if(mode==='target') {
    const {default:cases}=await import(pathToFileURL(target).href);
    if(!Array.isArray(cases)||!cases.length) throw Error('No target cases');
    for(const c of cases) {
      if(!c.name || typeof c.run!=='function' || !['preedit','geometry','history'].includes(c.group)) throw Error('Invalid case');
      const before=assertions;await c.run({assert,create});
      if(assertions===before) throw Error('Case has no assertions: '+c.name);
      groups[c.group]=(groups[c.group]||0)+1;
    }
    for(const g of ['preedit','geometry','history']) if(!groups[g]) throw Error('Missing group '+g);
  }
  console.log(JSON.stringify({ok:true,marker:'EDITOR_BASELINE_OK',assertions,observations,groups,networkCalls}));
} catch(error) {console.error(error.stack);process.exitCode=1;}
finally {await window.happyDOM.abort();window.close();}
