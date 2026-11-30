'use strict';

// Regression coverage for CEA-708 DLY/DLC handling in Cea708Stream.
// Service blocks are hand-built and fed as raw cc_data pairs so the
// scheduling can be exercised without an SEI/transport stack.

const test = require('node:test');
const assert = require('node:assert/strict');
const Cea708Stream = require('../lib/m2ts/caption-stream').Cea708Stream;

// DF# define window 0 (visible, one row) followed by one text character.
const define = (char) => [0x98, 0x20, 0, 0, 0, 18, 0, char.charCodeAt(0)];
const HDW = (mask) => [0x8a, mask];

// Build a full 708 packet (header + one service block) as cc_data bytes.
function packetBytes(service, cmd) {
  const rest = [(service << 5) | cmd.length, ...cmd];

  if ((1 + rest.length) % 2) {
    rest.push(0);
  }
  return [(1 + rest.length) / 2, ...rest];
}

function feedPairs(stream, data, pts, firstType) {
  for (let i = 0; i < data.length; i += 2) {
    stream.push({
      type: i === 0 ? firstType : 2,
      pts,
      ccData: data[i] * 256 + data[i + 1]
    });
  }
}

// Send one complete service block as a single 708 packet, then seal the
// accumulated packet so push708Packet actually parses it.
function pkt(stream, pts, cmd, service = 1) {
  feedPairs(stream, packetBytes(service, cmd), pts, 3);
  stream.push({ type: 3, pts, ccData: 0x0120 });
}

// Send the same packet bytes split across two 708 packets: a type 3
// start and a type 2 continuation, then seal.
function pktSplit(stream, pts, cmd, service = 1, splitAt = 2) {
  const data = packetBytes(service, cmd);

  stream.push({ type: 3, pts, ccData: data[0] * 256 + data[1] });
  for (let i = 2; i < splitAt; i += 2) {
    stream.push({ type: 2, pts, ccData: data[i] * 256 + data[i + 1] });
  }
  for (let i = splitAt; i < data.length; i += 2) {
    stream.push({ type: 2, pts, ccData: data[i] * 256 + data[i + 1] });
  }
  stream.push({ type: 3, pts, ccData: 0x0120 });
}

function collect() {
  const stream = new Cea708Stream();
  const list = [];

  stream.on('data', (cue) => list.push(cue));
  return { stream, list };
}

const cueSummary = (list) => list.map((cue) => [
  cue.stream,
  cue.text,
  cue.startPts,
  cue.endPts
]);

test('CEA708 delay', async (t) => {
  await t.test('delayed commands hold until the deadline and keep cue PTSs', () => {
    const { stream, list } = collect();

    pkt(stream, 9000, define('A'));
    // DLY 2 (0.2s = 18000 PTS) then HDW, both at PTS 10000.
    pkt(stream, 10000, [0x8d, 2, ...HDW(1)]);

    stream.advanceTo(27999);
    assert.equal(list.length, 0, 'nothing is due before the deadline');

    stream.advanceTo(28000);
    assert.deepEqual(cueSummary(list), [
      ['cc708_1', 'A', 9000, 28000]
    ]);
  });

  await t.test('the same input split across 708 packets keeps the same clock', () => {
    const single = collect();

    pkt(single.stream, 9000, define('A'));
    pkt(single.stream, 10000, [0x8d, 2, ...HDW(1)]);
    single.stream.advanceTo(28000);

    const split = collect();

    pkt(split.stream, 9000, define('A'));
    // Header/service block in the start packet, DLY parameter and HDW in
    // the continuation packet.
    pktSplit(split.stream, 10000, [0x8d, 2, ...HDW(1)], 1, 4);
    split.stream.advanceTo(27999);
    assert.equal(split.list.length, 0);
    split.stream.advanceTo(28000);

    assert.deepEqual(cueSummary(split.list), cueSummary(single.list));
    assert.deepEqual(cueSummary(split.list), [
      ['cc708_1', 'A', 9000, 28000]
    ]);
  });

  await t.test('each service keeps an independent delay queue', () => {
    const { stream, list } = collect();

    pkt(stream, 9000, define('A'));
    pkt(stream, 10000, define('B'), 2);

    // Service 1 delays its HDW until 33000.
    pkt(stream, 15000, [0x8d, 2, ...HDW(1)], 1);
    // Service 2 is unaffected and displays immediately.
    pkt(stream, 16000, HDW(1), 2);

    stream.advanceTo(32999);
    assert.deepEqual(cueSummary(list), [
      ['cc708_2', 'B', 10000, 16000]
    ]);

    stream.advanceTo(33000);
    assert.deepEqual(cueSummary(list), [
      ['cc708_2', 'B', 10000, 16000],
      ['cc708_1', 'A', 9000, 33000]
    ]);
  });

  await t.test('DLC releases the queue at its own PTS', () => {
    const { stream, list } = collect();

    pkt(stream, 9000, define('C'));
    // DLY 5 would hold everything until 55000. The 0x8e inside the SPA
    // command is a parameter byte, not a DLC opcode.
    pkt(stream, 10000, [0x8d, 5, 0x90, 0x8e, 0x02, ...HDW(1)]);

    stream.advanceTo(20000);
    assert.equal(list.length, 0);

    // Real DLC at PTS 20000: everything buffered must run now, in order.
    pkt(stream, 20000, [0x8e]);
    assert.deepEqual(cueSummary(list), [
      ['cc708_1', 'C', 9000, 20000]
    ]);

    stream.advanceTo(80000);
    assert.equal(list.length, 1, 'the original deadline must not replay anything');
  });

  await t.test('DLC cancels a queue that itself contains a nested DLY', () => {
    const { stream, list } = collect();

    pkt(stream, 9000, define('F'));
    // Live DLY 1 opens a deadline at 18000; the second DLY (3) and the
    // HDW are buffered behind it.
    pkt(stream, 9000, [0x8d, 1, 0x8d, 3, ...HDW(1)]);

    // DLC at 12000 must release everything immediately, and the nested
    // DLY must not reopen a delay.
    pkt(stream, 12000, [0x8e]);
    assert.deepEqual(cueSummary(list), [
      ['cc708_1', 'F', 9000, 12000]
    ]);

    stream.advanceTo(90000);
    assert.equal(list.length, 1, 'no nested deadline survives the DLC');
  });

  await t.test('RST drops the queue and old windows immediately', () => {
    const { stream, list } = collect();

    pkt(stream, 9000, define('D'));
    // HDW is buffered behind a 0.1s delay.
    pkt(stream, 10000, [0x8d, 1, ...HDW(1)]);

    // RST at 12000 flushes the currently displayed window and discards
    // everything still queued.
    pkt(stream, 12000, [0x8f]);

    assert.deepEqual(cueSummary(list), [
      ['cc708_1', 'D', 9000, 12000]
    ]);

    stream.advanceTo(50000);
    assert.equal(list.length, 1, 'the buffered HDW was discarded by RST');
  });

  await t.test('nested DLY builds the second deadline from the replay PTS', () => {
    const { stream, list } = collect();

    pkt(stream, 1000, define('E'));
    // Live DLY 1 -> first deadline 18000; the second DLY (2) and the HDW
    // are buffered, so the second deadline is measured from 18000 and
    // lands at 36000 rather than 9000 + 27000.
    pkt(stream, 9000, [0x8d, 1, 0x8d, 2, ...HDW(1)]);

    stream.advanceTo(17999);
    assert.equal(list.length, 0);
    stream.advanceTo(18000);
    assert.equal(list.length, 0, 'replay opens the second deadline, no cue yet');
    stream.advanceTo(35999);
    assert.equal(list.length, 0);
    stream.advanceTo(36000);
    assert.deepEqual(cueSummary(list), [
      ['cc708_1', 'E', 1000, 36000]
    ]);

    stream.advanceTo(90000);
    assert.equal(list.length, 1);
  });

  await t.test('streams without DLY keep their original output timing', () => {
    const { stream, list } = collect();

    pkt(stream, 9000, define('A'));
    pkt(stream, 18000, HDW(1));
    pkt(stream, 27000, []);

    assert.deepEqual(cueSummary(list), [
      ['cc708_1', 'A', 9000, 18000]
    ]);
  });
});
