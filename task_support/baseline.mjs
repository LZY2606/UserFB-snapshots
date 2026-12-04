import {registerHooks} from 'node:module';
import fs from 'node:fs';
import path from 'node:path';
import {pathToFileURL} from 'node:url';
import {fileURLToPath} from 'node:url';
import {Window} from './vendor/node_modules/happy-dom/lib/index.js';
registerHooks({resolve(specifier,context,next){try{return next(specifier,context)}catch(error){if(specifier.startsWith('.')&&!/\.[a-z]+$/i.test(specifier))return next(specifier+'.js',context);throw error;}},load(url,context,next){if(url.includes('/src/')&&url.endsWith('.js'))return {format:'module',source:fs.readFileSync(fileURLToPath(url),'utf8'),shortCircuit:true};return next(url,context);}});
const window=new Window({url:'http://localhost'});window.document.body.innerHTML='<div id="fixture"></div>';
for(const k of ['window','document','Node','HTMLElement','NodeFilter','Range','Event','Touch','TouchEvent','MouseEvent','getComputedStyle'])if(window[k])Object.defineProperty(globalThis,k,{configurable:true,value:typeof window[k]==='function'&&k==='getComputedStyle'?window[k].bind(window):window[k]});
Object.defineProperty(globalThis,'navigator',{configurable:true,value:window.navigator});
const requested=process.argv[2]||'tests/baseline.mjs', marker=process.argv[3]||'BASELINE_OK';
let checks=0;
try {
 const {run}=await import(pathToFileURL(path.resolve(requested)));
 if(typeof run!=='function')throw Error('Missing run(check) export');
 await run((condition,message)=>{checks++;if(!condition)throw Error(message);});
 if(checks<(requested==='tests/baseline.mjs'?6:10))throw Error('No substantive checks: '+checks);
 console.log(marker+' checks='+checks+' DOM=model-only layout=not-tested');
} finally {await window.happyDOM.abort();window.close();}
