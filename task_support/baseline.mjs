import assert from 'node:assert/strict';
import TinySDF from '../index.js';
class DeterministicInput extends TinySDF {
  _createCanvas() {
    return {getContext() {
      return {
        measureText() { return {width:3,actualBoundingBoxAscent:3,actualBoundingBoxDescent:0,
            actualBoundingBoxLeft:0,actualBoundingBoxRight:3}; },
        clearRect() {}, fillText() {},
        getImageData() {
          const data=new Uint8ClampedArray(36);
          for (let i=0; i<9; i++) data[4*i+3]=255;
          return {data};
        }
      };
    }};
  }
}
const result=new DeterministicInput({fontSize:8,buffer:2,radius:4,cutoff:0.25}).draw('x');
assert.deepEqual([result.width,result.height,result.glyphAdvance],[7,7,3]);
assert(result.data[24]>result.data[0] && result.data[24]>200 && result.data[0]<100);
console.log('BASELINE TinySDF center='+result.data[24]+' corner='+result.data[0]+' width='+result.width);
