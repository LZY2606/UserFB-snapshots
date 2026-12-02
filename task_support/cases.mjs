import fs from 'node:fs';
import assert from 'node:assert/strict';
const cfg=JSON.parse(fs.readFileSync('task_support/config.json','utf8'));
const {default:cases}=await import(new URL('../'+cfg.target,import.meta.url));
assert.ok(Array.isArray(cases)&&cases.length>0,'ZERO_CASES');
const stats=new Map(cfg.groups.map(g=>[g,{cases:0,checks:0}]));
for(const c of cases){
 assert.ok(stats.has(c.group)&&typeof c.name==='string'&&c.name.length>0&&typeof c.run==='function','INVALID_CASE');
 let checks=0;
 const check=(condition,message)=>{checks++;assert.equal(typeof condition,'boolean');assert.ok(condition,message||'TARGET_ASSERTION');};
 const result=await c.run(check);assert.ok(!result?.skip,'CASE_SKIP');assert.ok(checks>0,'ZERO_CHECKS');
 const s=stats.get(c.group);s.cases++;s.checks+=checks;
}
for(const [g,s]of stats){assert.ok(s.cases>0&&s.checks>0,'MISSING_GROUP');console.log(`GROUP ${g} cases=${s.cases} checks=${s.checks} COMPLETE`);}
console.log(`TARGET_COMPLETE cases=${cases.length}`);
