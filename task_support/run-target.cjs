// Required groups must execute checked assertions, not just print a success marker.
const { pathToFileURL } = require('node:url');
const path = require('node:path');
const assert = require('node:assert/strict');
(async()=>{
 const groups=['identity', 'gesture', 'session', 'fields'];
 const module=await import(pathToFileURL(path.join(__dirname,'contracts.mjs')).href);
 let total=0;
 for(const group of groups){
   assert.equal(typeof module[group],'function',`Missing group ${group}`);
   let count=0;
   const check={equal(a,b,message){assert.deepEqual(a,b,message);count++;},ok(value,message){assert.ok(value,message);count++;},throws(fn,error){assert.throws(fn,error);count++;}};
   await module[group](check);
   assert.ok(count>=2,`${group} needs at least two executed assertions`);
   total+=count;
 }
 console.log(`TARGET_OK groups=${groups.length} assertions=${total}`);
})().catch(error=>{console.error(error);process.exitCode=1;});
