'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const Cea708Stream = require('../lib/m2ts/caption-stream').Cea708Stream;

// Hand-built CEA-708 service blocks. Each call is one complete 708 packet
// carrying a single service block, so a service's commands can be spread
// across several packets (and, when needed, several PTS values).
const pushBlock = function(stream, pts, service, commands) {
  const rest = [(service << 5) | commands.length, ...commands];

  // A 708 packet starts with its sequence/size byte and is consumed as
  // 16-bit ccData pairs, so pad the block to an even byte count.
  if ((1 + rest.length) % 2) {
    rest.push(0);
  }

  const data = [(1 + rest.length) / 2, ...rest];

  for (let i = 0; i < data.length; i += 2) {
    stream.push({
      type: i ? 2 : 3,
      pts,
      ccData: (data[i] << 8) | data[i + 1]
    });
  }
};

// A packet with no commands. Pushing it finalizes the previous 708 packet
// without adding any timing information of its own.
const endPacket = function(stream, pts) {
  pushBlock(stream, pts, 1, []);
};

// DF0, visible, one row, 18 columns, followed by one character of text.
const defineWindow = function(ch) {
  return [0x98, 0x20, 0, 0, 0, 18, 0, ch.charCodeAt(0)];
};

const HDW = [0x8a, 0x01]; // hide window 0
const DLY = function(tenths) {
  return [0x8d, tenths];
};
const DLC = [0x8e];
const RST = [0x8f];

const collect = function() {
  const stream = new Cea708Stream();
  const list = [];

  stream.on('data', (caption) => list.push(caption));
  return {stream, list};
};

const summary = function(list) {
  return list.map((caption) => [
    caption.stream,
    caption.text,
    caption.startPts,
    caption.endPts
  ]);
};

test('CEA708 delay', () => {
  // DLY at 10000 with 0.1s (one tenth) holds the following HDW until
  // 10000 + 9000. The commands live in separate 708 packets.
  {
    const {stream, list} = collect();

    pushBlock(stream, 9000, 1, defineWindow('A'));
    endPacket(stream, 9000);
    pushBlock(stream, 10000, 1, DLY(1));
    endPacket(stream, 10000);
    pushBlock(stream, 15000, 1, HDW);
    endPacket(stream, 15000);

    stream.advanceTo(18999);
    assert.equal(list.length, 0, 'DLY must hold commands before the deadline');

    stream.advanceTo(19000);
    assert.deepEqual(summary(list), [['cc708_1', 'A', 9000, 19000]]);
  }

  // A delay on one service must not hold back another service.
  {
    const {stream, list} = collect();

    pushBlock(stream, 9000, 1, defineWindow('A'));
    endPacket(stream, 9000);
    pushBlock(stream, 10000, 1, DLY(2)); // deadline 28000
    endPacket(stream, 10000);
    pushBlock(stream, 10000, 1, HDW);
    endPacket(stream, 10000);

    pushBlock(stream, 10000, 2, defineWindow('B'));
    endPacket(stream, 10000);
    pushBlock(stream, 15000, 2, HDW);
    endPacket(stream, 15000);

    stream.advanceTo(15000);
    assert.deepEqual(summary(list), [['cc708_2', 'B', 10000, 15000]]);

    stream.advanceTo(27999);
    assert.equal(list.length, 1, 'service 1 is still delayed');

    stream.advanceTo(28000);
    assert.deepEqual(summary(list), [
      ['cc708_2', 'B', 10000, 15000],
      ['cc708_1', 'A', 9000, 28000]
    ]);
  }

  // DLC replays the held commands immediately at the DLC PTS.
  {
    const {stream, list} = collect();

    pushBlock(stream, 9000, 1, defineWindow('C'));
    endPacket(stream, 9000);
    pushBlock(stream, 10000, 1, DLY(5)); // deadline 55000
    endPacket(stream, 10000);
    pushBlock(stream, 10000, 1, HDW);
    endPacket(stream, 10000);
    pushBlock(stream, 12000, 1, DLC);
    endPacket(stream, 12000);

    assert.deepEqual(summary(list), [['cc708_1', 'C', 9000, 12000]]);

    stream.advanceTo(80000);
    assert.equal(list.length, 1, 'DLC must drain the queue');
  }

  // RST drops the service's held commands and resets its old window.
  {
    const {stream, list} = collect();

    pushBlock(stream, 9000, 1, defineWindow('D'));
    endPacket(stream, 9000);
    pushBlock(stream, 10000, 1, DLY(1)); // deadline 19000
    endPacket(stream, 10000);
    pushBlock(stream, 10000, 1, HDW);
    endPacket(stream, 10000);
    pushBlock(stream, 12000, 1, RST);
    endPacket(stream, 12000);

    // RST flushes the visible old window at its own PTS.
    assert.deepEqual(summary(list), [['cc708_1', 'D', 9000, 12000]]);

    stream.advanceTo(50000);
    assert.equal(list.length, 1, 'RST must discard queued commands');
  }

  // A queued DLY starts a second deadline from the PTS at which it actually
  // executes; the command behind it stays queued.
  {
    const {stream, list} = collect();

    pushBlock(stream, 1000, 1, defineWindow('F'));
    endPacket(stream, 1000);
    pushBlock(stream, 9000, 1, [].concat(DLY(1), DLY(2)));
    endPacket(stream, 9000);
    pushBlock(stream, 9000, 1, HDW);
    endPacket(stream, 9000);

    stream.advanceTo(17999);
    assert.equal(list.length, 0);

    stream.advanceTo(18000);
    assert.equal(list.length, 0, 'nested DLY re-arms from its execution PTS');

    stream.advanceTo(35999);
    assert.equal(list.length, 0);

    stream.advanceTo(36000);
    assert.deepEqual(summary(list), [['cc708_1', 'F', 1000, 36000]]);
  }

  // 0x8e is a legitimate DLY parameter value (142 tenths), not a DLC.
  {
    const {stream, list} = collect();

    pushBlock(stream, 9000, 1, defineWindow('G'));
    endPacket(stream, 9000);
    pushBlock(stream, 10000, 1, DLY(0x8e)); // deadline 1288000
    endPacket(stream, 10000);
    pushBlock(stream, 10000, 1, HDW);
    endPacket(stream, 10000);

    stream.advanceTo(12000);
    assert.equal(list.length, 0, '0x8e parameter must not cancel the delay');

    stream.advanceTo(1287999);
    assert.equal(list.length, 0);

    stream.advanceTo(1288000);
    assert.deepEqual(summary(list), [['cc708_1', 'G', 9000, 1288000]]);
  }

  // The same commands produce the same clock whether they arrive in one 708
  // packet or are split into several.
  {
    const joined = collect();

    pushBlock(joined.stream, 9000, 1, [].concat(defineWindow('H'), DLY(1), HDW));
    endPacket(joined.stream, 9000);
    joined.stream.advanceTo(18000);

    const split = collect();

    pushBlock(split.stream, 9000, 1, defineWindow('H'));
    endPacket(split.stream, 9000);
    pushBlock(split.stream, 9000, 1, DLY(1));
    endPacket(split.stream, 9000);
    pushBlock(split.stream, 9000, 1, HDW);
    endPacket(split.stream, 9000);
    split.stream.advanceTo(18000);

    assert.deepEqual(summary(split.list), summary(joined.list));
    assert.deepEqual(summary(split.list), [['cc708_1', 'H', 9000, 18000]]);
  }

  // flush/partialFlush must not fabricate time or drop unexpired commands.
  {
    const {stream, list} = collect();

    pushBlock(stream, 9000, 1, defineWindow('I'));
    endPacket(stream, 9000);
    pushBlock(stream, 10000, 1, DLY(1)); // deadline 19000
    endPacket(stream, 10000);
    pushBlock(stream, 10000, 1, HDW);
    endPacket(stream, 10000);

    stream.flush();
    stream.partialFlush();
    assert.equal(list.length, 0, 'flush must not replay undelayed commands');

    stream.advanceTo(19000);
    assert.deepEqual(summary(list), [['cc708_1', 'I', 9000, 19000]]);
  }
});
