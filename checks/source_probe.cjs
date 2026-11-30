const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const done = [];
const room = vm.createContext({onmessage: null, postMessage: msg => { if (msg.buffer) done.push([...msg.buffer]); }});
vm.runInContext(fs.readFileSync('player-worker.js', 'utf8'), room);
function makeSong() {
  const i = Array(29).fill(0);
  Object.assign(i, {1: 180, 2: 128, 6: 128, 11: 8, 12: 6, 20: 1, 21: 140, 22: 40, 24: 32, 25: 128, 26: 3, 27: 120, 28: 1});
  return {rowLen: 16, patternLen: 2, endPattern: 1, numChannels: 1,
    songData: [{i, p:[1, 0], c:[{n:[128, 0], f:[0, 0]}]}]};
}
room.onmessage({data:{cmd:'generate',song:makeSong()}});
room.onmessage({data:{cmd:'generate',song:makeSong(),
  opts:{firstRow:1,lastRow:1,firstCol:0,lastCol:0}}});
assert.equal(done[0].length,128);
assert.equal(done[1].length,64);
assert(done[0].slice(64).some(n => n!==0));
assert(done[1].every(n => n===0));
console.log('baseline ok');
