import assert from 'node:assert/strict';
import fs from 'node:fs';
import {pathToFileURL} from 'node:url';
const groups=['coupled','publication','roundtrip','native'];
const target=new URL('../test/affine_rig.test.mjs',import.meta.url);assert(fs.statSync(target).size>0,'empty test');
const cases=[];let open=true;
const registry={add(group,name,run){assert(open&&groups.includes(group)&&typeof name==='string'&&name&&typeof run==='function','invalid registration');assert(!cases.some(x=>x.group===group&&x.name===name),'duplicate');cases.push({group,name,run});}};
const m=await import(pathToFileURL(target.pathname));assert.equal(typeof m.default,'function');await m.default(registry);open=false;assert(cases.length>0,'zero cases');
for(const g of groups){let count=0,checks=0;for(const c of cases.filter(x=>x.group===g)){let n=0;const check=(ok,msg)=>{n++;assert.equal(ok,true,msg||c.name);};await c.run({check});assert(n>0,'no assertions '+c.name);checks+=n;count++;}assert(count>0&&checks>=3,'missing/empty group '+g);console.log(`GROUP ${g} cases=${count} checks=${checks} COMPLETE`);}
console.log(`TARGET_COMPLETE cases=${cases.length}`);
