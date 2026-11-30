const assert=require('node:assert/strict');
const {Muxer,ArrayBufferTarget}=require('../.task-build/index.js');
const packet=new Uint8Array([0xf8,0xff,0xfe]);
const head=new Uint8Array([79,112,117,115,72,101,97,100,1,1,56,1,0x80,0xbb,0,0,0,0,0]);
const meta={decoderConfig:{description:head}};
function lookup(out,key) {
   const data=Buffer.from(out), at=data.indexOf(Buffer.from(key));
   if(at<0) return null;
   const first=data[at+key.length];
   assert.ok(first&0x80);
   return data.subarray(at+key.length+1,at+key.length+1+(first&0x7f));
}

const target=new ArrayBufferTarget();
const m=new Muxer({target,audio:{codec:'A_OPUS',numberOfChannels:1,sampleRate:48000}});
m.addAudioChunkRaw(packet,'key',0,meta);
m.addAudioChunkRaw(packet,'key',20000);
m.finalize();
const b=Buffer.from(target.buffer);
assert.equal(b.subarray(0,4).toString('hex'),'1a45dfa3');
assert.ok(b.includes(Buffer.from([0xa3,0x10,0,0,7,0x82,0,0,0x80,...packet])));
assert.ok(b.length>300);
console.log('WEBM_BASELINE ebml=1 simple_audio=1 bytes=1');
