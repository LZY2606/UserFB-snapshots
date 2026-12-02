const assert=require('node:assert/strict');
const fs=require('node:fs');
const vm=require('node:vm');
const {Module}=require('../dist/encoderWorker.min.js');
const worker=vm.runInNewContext(fs.readFileSync('src/encoderWorker.js','utf8'),{Module,onmessage:null});
const enc=new worker.OggOpusEncoder({numberOfChannels:2, originalSampleRate:44100,
    maxFramesPerPage:1, serial:7},Module);
const a=Float32Array.from({length:441},(_,i)=>0.3*Math.sin(i/8));
const b=Float32Array.from(a,x=>-0.5*x);
assert.equal(enc.interleave===undefined,false);
const pages=[enc.generateIdPage(),enc.generateCommentPage(),
    ...enc.encode([a,b]),...enc.encode([a,b]),...enc.encodeFinalFrame()];
assert(pages.length>=3);
assert(pages.every(p=>Buffer.from(p.page).subarray(0,4).toString()==='OggS'));
assert(pages.some(p=>p.samplePosition>0 && p.page.length>28));
enc.destroy();
console.log('baseline ok');
