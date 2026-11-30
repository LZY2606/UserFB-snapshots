import MediaInfo from '../src/core/media-info.js';
import assert from 'node:assert/strict';
const m=new MediaInfo();
m.hasKeyframesIndex=true;
m.keyframesIndex={times:[0,600,1700],filepositions:[13,140,360]};
assert.ok(m.isSeekable());
const seek=m.getNearestKeyframe(1600);
assert.deepEqual(seek,{index:1,milliseconds:600,fileposition:140});
console.log('FLV_SEEK_BASELINE floor_index='+seek.index+' fileposition='+seek.fileposition);
