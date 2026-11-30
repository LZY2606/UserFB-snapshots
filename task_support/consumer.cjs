'use strict';
const fs=require('node:fs'),assert=require('node:assert/strict');
const J=require('./load.cjs')(),data=fs.readFileSync('fixtures/bframes.m1v'),ref=fs.readFileSync('fixtures/bframes.yuv');
let frames=0,callbacks=0,max=0,total=0,count=0;
const decoder=new J.Decoder.MPEG1Video({decodeFirstFrame:false,decodeBFrames:true,onVideoDecode(){callbacks++;}});
assert.equal(typeof decoder.finish,'function','finish entry required');
decoder.connect({resize(w,h){assert.equal(w,48);assert.equal(h,32);},render(y,cr,cb){
  assert.ok(frames<12);
  const planes=[y,cb,cr]; // raw yuv420p orders Cb before Cr
  let offset=frames*2304;
  for(const plane of planes)for(const x of plane){const e=Math.abs(x-ref[offset++]);max=Math.max(max,e);total+=e;count++;}
  frames++;
}});
decoder.write(0,data);
decoder.finish();
let successful=0;
while(decoder.decode()){assert.ok(++successful<=12);assert.equal(frames,successful);assert.equal(callbacks,successful);assert.ok(Math.abs(decoder.currentTime-successful/25)<1e-9);}
assert.equal(frames,12);assert.equal(successful,12);assert.equal(callbacks,12);
assert.ok(max<=4&&total/count<=1,`pixel error max=${max} mean=${total/count}`);
for(let i=0;i<3;i++){decoder.finish();assert.equal(decoder.decode(),false);}
assert.equal(frames,12);assert.equal(callbacks,12);
console.log(`BFRAMES_CONSUMER_OK frames=${frames} max_error=${max} mean_error=${total/count}`);
