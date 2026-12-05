const native = require('node:assert/strict');
const {pathToFileURL} = require('node:url');
const path = require('node:path');
const {createWindow, load} = require('./host.cjs');
const required = ["branch", "draft", "resource", "dismiss", "errors"];
const counts = new Map();
let active = null, pending = 0;
const methods = new Proxy(native, {
  apply(fn, self, args) { if (!active) throw Error('assert outside check'); counts.set(active, counts.get(active)+1); return Reflect.apply(fn,self,args); },
  get(obj,key) { const value=obj[key]; return typeof value === 'function' ? (...args) => {
    if (!active) throw Error('assert outside check'); counts.set(active, counts.get(active)+1); return value(...args);
  } : value; }
});
async function check(name, fn) {
  if (!required.includes(name) || counts.has(name) || active) throw Error('invalid or overlapping group '+name);
  counts.set(name,0); active=name; pending++;
  try { await fn(methods); } finally { active=null; pending--; }
  if (counts.get(name)<1) throw Error('empty group '+name);
}
(async () => {
  const mod = await import(pathToFileURL(path.join(__dirname,'contracts.mjs')).href);
  if (typeof mod.default !== 'function') throw Error('default test function required');
  await mod.default({assert: methods, check, createWindow, load});
  if (pending || required.some(g => !counts.get(g))) throw Error('missing or unfinished groups');
  console.log(JSON.stringify({marker:'contracts-completed',groups:required,counts:required.map(g=>counts.get(g))}));
})().catch(e=>{console.error(e);process.exitCode=1;});
