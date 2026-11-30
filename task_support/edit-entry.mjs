import assert from 'node:assert/strict';
import {createGlyphEditSession} from '../index.js';

const radius=3,cutoff=.25;
function reference(coverage,w,h) {
  const result=new Uint8ClampedArray(w*h);
  for(let y=0;y<h;y++) for(let x=0;x<w;x++){
    let outer=1e20,inner=1e20;
    for(let j=-1;j<=h;j++) for(let i=-1;i<=w;i++){
      const a=j>=0&&j<h&&i>=0&&i<w?coverage[j*w+i]:0;
      const d=(x-i)*(x-i)+(y-j)*(y-j);
      const q=.5-Math.pow(a/255,1/2.2);
      if(a!==0) outer=Math.min(outer,d+Math.max(0,q*Math.abs(q)));
      if(a!==255) inner=Math.min(inner,d+Math.max(0,-q*Math.abs(q)));
    }
    result[y*w+x]=255*(1-cutoff)-(255/radius)*(Math.sqrt(outer)-Math.sqrt(inner));
  }
  return result;
}

const w=15,h=13;
const original=new Uint8Array(w*h);
for(let y=3;y<=8;y++) for(let x=4;x<=10;x++) original[y*w+x]=255;
original[3*w+3]=128;
original[8*w+11]=90;
const editor=createGlyphEditSession(original,w,h,w,{radius,cutoff});
const before=reference(original,w,h);
assert.deepEqual(editor.snapshot(),before);
const patches=[
  {x:6,y:5,width:3,height:1,stride:4,data:new Uint8Array([0,0,0,255])},
  {x:8,y:5,width:1,height:2,stride:1,data:new Uint8Array([150,10])}
];
const got=editor.update(patches);
const edited=original.slice();
edited.set([0,0,150],5*w+6);
edited[6*w+8]=10;
const expected=reference(edited,w,h);
assert.notDeepEqual(expected,before);
assert.deepEqual(editor.snapshot(),expected);
const painted=before.slice();
assert(got.width>0 && got.height>0 && got.data.length===got.width*got.height);
for(let y=0;y<got.height;y++)
  painted.set(got.data.subarray(y*got.width,(y+1)*got.width),(got.y+y)*w+got.x);
assert.deepEqual(painted,expected);
assert.equal(editor.update(patches).data.length,0);
assert.throws(()=>editor.update([{...patches[0],x:w}]));
assert.deepEqual(editor.snapshot(),expected);

const large=createGlyphEditSession(new Uint8Array(120*100),120,100,120,{radius,cutoff});
const window=large.update([{x:59,y:49,width:1,height:1,stride:1,data:new Uint8Array([255])}]);
assert(Number.isSafeInteger(window.workPixels) && window.workPixels>0 && window.workPixels<=19*19);
console.log('FIXED_CONSUMER TinySDF independent seeded-distance byte reference and bounded update');
