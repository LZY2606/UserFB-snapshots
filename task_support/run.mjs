import {readFile} from 'node:fs/promises';
import {registerHooks} from 'node:module';
import {Window} from '../testdata/public-dom-runtime/dom.mjs';
const mode=process.argv[2];
if(!['baseline','target'].includes(mode))throw Error('usage: node task_support/run.mjs baseline|target');
if(mode==='target'&&!(await readFile('tests/grouped.test.js','utf8')).trim())throw Error('tests/grouped.test.js is empty');
registerHooks({resolve(specifier,context,next){
 try{return next(specifier,context);}catch(e){if(specifier.startsWith('.')&&!specifier.endsWith('.js'))return next(specifier+'.js',context);throw e;}
}});
const window=new Window({url:'http://localhost/task_support/check.html?mode='+mode});
window.document.write('<main></main><pre id="report" data-state="running"></pre>');
for(const key of ['window','document','navigator','location','HTMLElement','HTMLInputElement','HTMLTextAreaElement','Element','Node','DocumentFragment','Text','Event','CustomEvent','InputEvent','KeyboardEvent','MouseEvent'])Object.defineProperty(globalThis,key,{value:key==='window'?window:window[key],configurable:true});
try{
 await import('./checks.js');
 const report=document.querySelector('#report');
 if(report.dataset.state!=='pass')throw Error(report.textContent||'checks did not complete');
 console.log(report.textContent);
}finally{await window.happyDOM.abort();window.close();}
