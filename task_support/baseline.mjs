import assert from 'node:assert/strict';

globalThis.self = globalThis;
const {default: MP4Remuxer} = await import('../src/remux/mp4-remuxer.js');
const remuxer = new MP4Remuxer({isLive: false});
const producer = {};
remuxer.bindDataSource(producer);
const init = [];
const media = [];
remuxer.onInitSegment = (type, segment) => init.push([type, segment]);
remuxer.onMediaSegment = (type, segment) => media.push([type, segment]);

producer.onTrackMetadata('video', {
    type: 'video', id: 1, timescale: 1000, duration: 1000, refSampleDuration: 40,
    codec: 'avc1.42001e', codecWidth: 16, codecHeight: 16,
    presentWidth: 16, presentHeight: 16, avcc: new Uint8Array([1, 66, 0, 30, 0xff, 0xe0, 0])
});
const packet = (dts, cts, key) => ({
    dts, cts, isKeyframe: key, fileposition: dts, length: 6,
    units: [{data: new Uint8Array([0, 0, 0, 2, key ? 0x65 : 0x41, 0x80])}]
});
producer.onDataAvailable({samples: []}, {
    type: 'video', id: 1, sequenceNumber: 0, length: 12,
    samples: [packet(1000, 0, true), packet(1040, 40, false)]
});
remuxer.flushStashedSamples();
assert.equal(init.length, 1);
assert.equal(media.length, 2);
assert.deepEqual(media.map(([, segment]) => segment.info.beginDts), [0, 40]);
assert.deepEqual(media.map(([, segment]) => segment.info.beginPts), [0, 80]);
for (const [type, {data, sampleCount}] of media) {
    assert.equal(type, 'video');
    assert.equal(sampleCount, 1);
    const box = Buffer.from(data);
    assert.equal(box.subarray(4, 8).toString(), 'moof');
    assert.equal(box.subarray(box.readUInt32BE(0) + 4, box.readUInt32BE(0) + 8).toString(), 'mdat');
}
console.log('FLV_REMUX fragments=2 decode_ms=0,40 presentation_ms=0,80');
