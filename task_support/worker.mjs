import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';
const [file,names]=process.argv.slice(2);
const mod=await import(pathToFileURL(process.cwd()+'/'+file));
for(const name of JSON.parse(names)){
 assert.equal(typeof mod[name],'function','Missing group '+name);
 let count=0;
 await mod[name]({check(condition,message){assert.ok(condition,message);count++;}});
 assert.ok(count>0,'No assertions in '+name);
 console.log('PASS '+name+' checks='+count);
}
process.send?.({done:true});process.disconnect?.();
