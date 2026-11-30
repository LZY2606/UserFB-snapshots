import assert from 'node:assert/strict';
import { Muxer, ArrayBufferTarget } from '../src/index.ts';
const target = new ArrayBufferTarget();
const mux = new Muxer({
  target,
  fastStart: 'fragmented',
  audio: { codec: 'aac', numberOfChannels: 2, sampleRate: 48000 }
});
mux.addAudioChunkRaw(new Uint8Array([3, 5, 8]), 'key', 0, 21333);
mux.addAudioChunkRaw(new Uint8Array([7, 9]), 'key', 21333, 21333);
mux.finalize();
const bytes = new Uint8Array(target.buffer);
const view = new DataView(target.buffer);
const names = [];
for (let at = 0; at < bytes.length;) {
  const size = view.getUint32(at);
  assert.ok(size >= 8 && at + size <= bytes.length);
  names.push(String.fromCharCode(...bytes.subarray(at + 4, at + 8)));
  at += size;
}
assert.deepEqual(names, ['ftyp', 'moov', 'moof', 'mdat', 'mfra']);
console.log('MP4_MUX_BASELINE', names.join(' '));
