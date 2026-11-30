const assert=require('node:assert/strict');
const {Muxer,ArrayBufferTarget}=require('../.task-build/index.js');
const packet=new Uint8Array([0xf8,0xff,0xfe]);
const head=new Uint8Array([79,112,117,115,72,101,97,100,1,1,56,1,0x80,0xbb,0,0,0,0,0]);
const make=description=>({decoderConfig:{description}});
function readElementList(bytes,start=0,end=bytes.length){
  let items=[];
  function take(p,id){
    let n=1, marker=128;
    while(n<=8 && !(bytes[p]&marker)){marker>>=1;n++;}
    assert.ok(marker&&p+n<=end);
    let val=(id?bytes[p]:bytes[p]&~marker);
    for(let i=1;i<n;i++)val=val*256+bytes[p+i];
    assert.ok(Number.isSafeInteger(val));
    return [val,n];
  }
  while(start<end){
    const [id,incr]=take(start,true);
    const [size,n]=take(start+incr,false);
    const from=start+incr+n, until=from+size;
    assert.ok(until<=end&&until>start);
    items.push({id,from,until,bytes:bytes.subarray(from,until)});
    start=until;
  }
  return items;
}
const opts={audio:{codec:'A_OPUS',numberOfChannels:1,sampleRate:48000,opusTrim:{preSkipSamples:312}}};
const target=new ArrayBufferTarget(), m=new Muxer({target,...opts});
const bad=head.slice();bad[10]=55;
assert.throws(()=>m.addAudioChunkRaw(packet,'key',0,make(bad),{decodedSamples:960}));
m.addAudioChunkRaw(packet,'key',0,make(head),{decodedSamples:960});
assert.throws(()=>m.addAudioChunkRaw(packet,'key',20000,undefined,{decodedSamples:960,discardPaddingSamples:960}));
m.addAudioChunkRaw(packet,'key',20000,undefined,{decodedSamples:960,discardPaddingSamples:188});
assert.throws(()=>m.addAudioChunkRaw(packet,'key',40000,undefined,{decodedSamples:960}));
m.finalize();
const bytes=Buffer.from(target.buffer);
const top=readElementList(bytes);
const inner=x=>readElementList(bytes,x.from,x.until);
const get=(xs,id)=>{const s=xs.find(x=>x.id===id);assert.ok(s, 'missing EBML '+id.toString(16));return s;};
const seg=inner(get(top,0x18538067)), tr=inner(get(seg,0x1654ae6b)), audio=inner(get(tr,0xae));
const dc=get(audio,0x56aa).bytes, preroll=get(audio,0x56bb).bytes;
function ebmlInteger(data,signed=false){
  assert.ok(data.length>0&&data.length<=8);
  let n=0n;
  for(const ch of data)n=n*256n+BigInt(ch);
  return signed?BigInt.asIntN(data.length*8,n):n;
}

assert.equal(ebmlInteger(dc),6500000n);
assert.equal(ebmlInteger(preroll),80000000n);
const all=seg.filter(x=>x.id===0x1f43b675).flatMap(inner);
assert.equal(all.filter(x=>x.id===0xa3).length,1);
const last=inner(get(all,0xa0)), discard=get(last,0x75a2).bytes;
assert.equal(ebmlInteger(discard,true),3916667n);
const block=get(last,0xa1).bytes;
assert.deepEqual(block.subarray(4),Buffer.from(packet));
const duration=get(inner(get(seg,0x1549a966)),0x4489).bytes;
assert.ok(Math.abs(duration.readDoubleBE(0)-29.583333)<1e-6);
console.log('WEBM_OPUS_TRIM_OK valid_ebml=1 declared_ends=1 unchanged_payload=1 rejected_timing=1');
