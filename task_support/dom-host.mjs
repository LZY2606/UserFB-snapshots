import { Window } from './vendor/node_modules/happy-dom/lib/index.js';
import { readFileSync } from 'node:fs';
export function createHost(markup = '') {
  const window = new Window({url:'http://offline.invalid/', settings:{disableCSSFileLoading:true,disableJavaScriptFileLoading:true,disableComputedStyleRendering:true,enableJavaScriptEvaluation:true}});
  window.document.body.innerHTML = markup;
  let now = 0, sequence = 0; const jobs = new Map();
  window.setTimeout = (fn, delay = 0, ...args) => { const id=++sequence; jobs.set(id,{at:now+Number(delay),fn:()=>fn(...args)}); return id; };
  window.clearTimeout = id => jobs.delete(id);
  const clock = {get now(){return now;}, tick(ms){const end=now+ms;let limit=10000;while(true){const next=[...jobs].filter(([,j])=>j.at<=end).sort((a,b)=>a[1].at-b[1].at||a[0]-b[0])[0];if(!next)break;if(!--limit)throw Error('Timer loop');now=next[1].at;jobs.delete(next[0]);next[1].fn();}now=end;}, pending(){return jobs.size;}};
  // Production code evaluated in the DOM window; no replacement component or hand-written DOM.
  const load = path => window.eval(readFileSync(new URL(path,import.meta.url),'utf8'));
  return {window,document:window.document,clock,load,async dispose(){jobs.clear();await window.happyDOM.close();}};
}
