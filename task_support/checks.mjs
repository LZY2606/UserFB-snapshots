import assert from 'node:assert/strict';
let broken=false;process.on('exit',()=>{if(broken)process.exitCode=1;});
export async function verify(run){
 let count=0,failed=false;
 try{await run((value,message)=>{count++;if(!value){failed=true;broken=true;}assert.ok(value,message);});assert.ok(count>0,'case needs state assertions');assert.ok(!failed,'caught assertion remains failed');console.log('CONTRACT_ASSERTIONS_OK');}
 catch(error){broken=true;throw error;}
}
