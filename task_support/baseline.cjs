'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const load = require('./load.cjs');
function decode(file) {
  const JSMpeg=load(), hashes=[];
  const decoder=new JSMpeg.Decoder.MPEG1Video({decodeFirstFrame:false});
  decoder.connect({resize(w,h){assert.equal(w,48);assert.equal(h,32);},render(y,cr,cb){
    assert.equal(y.length,1536);assert.equal(cr.length,384);assert.equal(cb.length,384);
    hashes.push(crypto.createHash('sha256').update(y).update(cr).update(cb).digest('hex'));
  }});
  decoder.write(0,fs.readFileSync(path.join(__dirname,'../fixtures',file)));
  let calls=0;
  while(decoder.decode()){assert.ok(++calls<100);}
  assert.equal(calls,12);assert.equal(decoder.currentFrame,12);
  assert.ok(Math.abs(decoder.currentTime-12/25)<1e-12);
  return hashes;
}
const normal=decode('ip.m1v');
const expected=JSON.parse(fs.readFileSync(path.join(__dirname,'ip-hashes.json')));
assert.deepEqual(normal,expected);
assert.equal(normal.length,12);assert.ok(new Set(normal).size>1);
console.log('BASELINE_IP_OK frames=12 pixels=2304 sha256='+crypto.createHash('sha256').update(normal.join('\n')).digest('hex'));
const legacy=decode('bframes.m1v');
assert.equal(legacy.length,5);
console.log('BASELINE_B_GAP pictures=12 rendered=5 skipped=7');
