import assert from 'node:assert/strict';
import {createHost} from './dom-host.mjs';
const mode=process.argv[2],host=createHost();
try{
 const file=mode==='target'?'../test/documents.dom.mjs':'./baseline.js';
 const {run}=await import(file);if(typeof run!=='function')throw Error('Test must export run(check, host)');
 let checks=0;await run((condition,message)=>{assert.ok(condition,message);checks++;},host);
 assert.ok(checks>=(mode==='target'?20:13),'Too few checks');
 console.log((mode==='target'?'TARGET':'BASELINE')+'_COMPLETE DOM checks='+checks+' viewport=1280x800 other=640x480');
 process.send?.({kind:'WINBOX_DOM_COMPLETE',mode,checks});
}finally{host.close();}
