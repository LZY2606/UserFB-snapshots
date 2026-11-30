'use strict';
const assert=require('node:assert/strict');
const tests=require('../test/contour-index.js');const groups=['topology','geometry','selection'];
assert(Array.isArray(tests.cases)&&tests.cases.length>0&&tests.cases.length<10000,'nonempty cases required');let total=0;
for(const group of groups){let n=0,sum=0;for(const entry of tests.cases){assert(entry&&typeof entry.name==='string'&&typeof entry.run==='function');assert(groups.includes(entry.group),'unknown group');if(entry.group!==group)continue;let checks=0;const c={check(value,message){checks++;assert.equal(value,true,message||'contract check failed');}};const r=entry.run(c);assert.equal(r,undefined,'synchronous no-return callback required');assert(checks>0,'no assertions');console.log(`CASE ${group} ${entry.name} checks=${checks}`);n++;sum+=checks;total++;}assert(n>0&&sum>0,'empty group');console.log(`GROUP ${group} cases=${n} checks=${sum} COMPLETE`);}
assert.equal(total,tests.cases.length);console.log(`TARGET_COMPLETE cases=${total}`);
