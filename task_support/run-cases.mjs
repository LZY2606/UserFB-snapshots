import fs from 'node:fs';
import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';
import path from 'node:path';
const config=JSON.parse(fs.readFileSync(new URL('./target-config.json',import.meta.url)));
if(fs.existsSync(new URL('./register.mjs',import.meta.url))) await import('./register.mjs');
const target=path.resolve(config.target);
if(!fs.existsSync(target)) throw new Error('Missing target suite: '+config.target);
const {cases}=await import(pathToFileURL(target));
if(!cases||typeof cases!=='object') throw new Error('Export cases object required');
for(const name of config.groups){
 if(typeof cases[name]!=='function')throw new Error('Missing case '+name);
 let count=0,open=true;
 const check=(actual,expected,label)=>{if(!open)throw new Error('Late assertion');count++;assert.deepEqual(actual,expected,label);};
 await cases[name](check);open=false;
 if(count===0)throw new Error('No assertions in '+name);
 console.log('PASS '+name+' assertions='+count);
}
console.log('SUITE_DONE '+config.groups.length);
