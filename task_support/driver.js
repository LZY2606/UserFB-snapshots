const path=require('node:path');
const cases=require(path.resolve('task_tests/log_map.js'));
const groups=['connection','coordinates','decal'];
if(!Array.isArray(cases)||!cases.length||cases.length>10000)throw Error('missing cases');
let total=0;
for(const group of groups){let ran=0,count=0;
 for(const c of cases){
  if(!c||!groups.includes(c.group)||typeof c.name!=='string'||typeof c.run!=='function')throw Error('bad case');
  if(c.group!==group)continue;
  let n=0;
  c.run((value,message)=>{n++;if(!value)throw Error(message||'assertion failed');});
  if(!n)throw Error('case without checks');ran++;count+=n;total++;
 }
 if(!ran||!count)throw Error('empty group '+group);
 console.log(`GROUP ${group} cases=${ran} checks=${count} COMPLETE`);
}
if(total!==cases.length)throw Error('unrun cases');
console.log(`TARGET_COMPLETE cases=${total}`);
