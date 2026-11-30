import {planVerifiedSeek} from '../src/core/verified-seek.js';
import assert from 'node:assert/strict';
const data=new Uint8Array(125), view=new DataView(data.buffer);
function tag(at,nal,timestamp,previousSize=21){
  data[at]=9;
  data[at+3]=10;
  data[at+4]=(timestamp>>>16)&255;
  data[at+5]=(timestamp>>>8)&255;
  data[at+6]=timestamp&255;
  data[at+7]=timestamp>>>24;
  data[at+11]=0x17;
  data[at+12]=1;
  view.setUint32(at+16,1);
  data[at+20]=nal;
  view.setUint32(at+21,previousSize);
}
tag(20,0x65,100);
tag(50,0x41,500);
tag(75,0x65,650);
tag(100,0x65,720,18);
const base=3000;
let reads=0;
const safe=async(p,n)=>{
  reads++;
  assert.ok(n<=16&&p>=0&&p+n<=data.length);
  return data.slice(p,p+n);
};
const table={times:[3100,3500,3550,3720],filepositions:[16,50,75,100]};
assert.deepEqual(await planVerifiedSeek(table,3800,data.length,safe,base),{index:0,milliseconds:3100,fileposition:20});
assert.ok(reads>0);
assert.equal(await planVerifiedSeek(table,3099,data.length,safe,base),null);
assert.equal(await planVerifiedSeek({times:[3500,3550],filepositions:[50,75]},3551,data.length,safe,base),null);
assert.equal(await planVerifiedSeek(table,3800,data.length-1,async(p,n)=>new Uint8Array(Math.max(0,n-1)),base),null);
console.log("FLV_SEEK_OK nalu_identity=1 offset_alias=1 stale_time=1 footer=1 short_read=1");
