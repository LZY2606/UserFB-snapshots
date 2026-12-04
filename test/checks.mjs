import fs from 'node:fs';
import {pathToFileURL} from 'node:url';
import assert from 'node:assert/strict';

const protocolPath = pathToFileURL(process.cwd() + '/cmd/server/web/protocol.js').href;
const {
  ERR, MAX_SKIPPED, Sender, Receiver, FlakyStore, MemoryStore, ProtocolError,
  fromHex, hex, parseFrame, textBytes, bytesText,
} = await import(protocolPath);

async function loadFixture() {
  return JSON.parse(fs.readFileSync('materials/channel.json', 'utf8'));
}

async function fixturePair(store) {
  const fixture = await loadFixture();
  const channelID = fromHex(fixture.channelIDHex);
  const rootKey = fromHex(fixture.rootKeyHex);
  return {
    channelID,
    rootKey,
    sender: new Sender(channelID, rootKey),
    receiver: new Receiver(channelID, rootKey, store),
    fixture,
  };
}

async function sendFrames(count) {
  const {sender, channelID, rootKey} = await fixturePair(new MemoryStore());
  const frames = [];
  for (let i = 0; i < count; i++) frames.push(await sender.send('m' + i, textBytes('text-' + i)));
  return frames;
}

async function expectCode(promise, code, label, c) {
  let error;
  try { await promise; } catch (e) { error = e; }
  c.ok(error instanceof ProtocolError, label + ': raises ProtocolError');
  c.equal(error?.code, code, label + ': error code is ' + code);
  return error;
}

const checks = [
  {
    name: 'normal',
    async run(c) {
      // A future index with a bad tag must not advance chain, cache keys,
      // persist, or publish plaintext.
      const store = new MemoryStore();
      const {receiver} = await fixturePair(store);
      const frames = await sendFrames(4);
      const bad = frames[3].slice();
      bad[bad.length - 1] ^= 0xff;

      const before = await receiver.snapshot();
      await expectCode(receiver.receive(bad), ERR.AUTHENTICATION, 'corrupted tag', c);
      const after = await receiver.snapshot();
      c.equal(after.nextIndex, 0, 'bad tag leaves chain index at 0');
      c.equal(after.skippedCount, 0, 'bad tag caches zero skipped keys');
      c.equal(after.chainDigest, before.chainDigest, 'bad tag leaves chain digest unchanged');
      c.equal(store.saves, 0, 'bad tag persists nothing');
      c.ok(!('plaintext' in after), 'snapshot exposes counters and digest only');

      // The genuine future frame still works afterwards (recoverable).
      const plaintext = await receiver.receive(frames[3]);
      c.equal(bytesText(plaintext), 'text-3', 'genuine future frame still authenticates');
      c.equal((await receiver.snapshot()).skippedCount, 3, 'genuine gap caches 3 skipped keys');

      // A forged far-ahead index is rejected before derivation and cannot
      // evict the keys cached above.
      const forged = frames[3].slice();
      forged[8] = 0; forged[9] = 0; forged[10] = 0; forged[11] = 0;
      forged[12] = 0; forged[13] = 0; forged[14] = 0; forged[15] = 200;
      const cached = await receiver.skippedIndexes();
      await expectCode(receiver.receive(forged), ERR.TOO_FAR_AHEAD, 'forged far-ahead index', c);
      c.equal((await receiver.snapshot()).skippedCount, cached.length, 'bounded rejection keeps cached keys');
      c.equal(store.saves, 1, 'rejected forged frame persisted nothing further');
    },
  },
  {
    name: 'counterexample',
    async run(c) {
      // Deliver 2, 0, 1 and then repeat 0. Every genuine index is delivered
      // exactly once; the repeat is rejected as a duplicate.
      const store = new MemoryStore();
      const {receiver} = await fixturePair(store);
      const frames = await sendFrames(3);

      const seen = [];
      for (const index of [2, 0, 1]) {
        const plaintext = await receiver.receive(frames[index]);
        seen.push(bytesText(plaintext));
        c.equal(bytesText(plaintext), 'text-' + index, 'index ' + index + ' delivers its own plaintext');
      }
      c.equal(seen, ['text-2', 'text-0', 'text-1'], 'out-of-order delivery preserves message binding');
      c.equal((await receiver.snapshot()).nextIndex, 3, 'next index advanced to 3');
      c.equal((await receiver.snapshot()).skippedCount, 0, 'all skipped keys consumed');

      await expectCode(receiver.receive(frames[0]), ERR.DUPLICATE, 'repeat index 0', c);
      c.equal((await receiver.snapshot()).skippedCount, 0, 'duplicate changes nothing');

      // Changed payload for an existing logical id must not reuse the index.
      const sender = new Sender(fromHex((await loadFixture()).channelIDHex), fromHex((await loadFixture()).rootKeyHex));
      const original = await sender.send('logical-a', textBytes('alpha'));
      const retry = await sender.send('logical-a', textBytes('alpha'));
      c.equal(hex(retry), hex(original), 'retry with same payload returns the saved ciphertext');
      await expectCode(sender.send('logical-a', textBytes('beta')), ERR.PAYLOAD_MISMATCH, 'changed payload', c);
      const next = await sender.send('logical-b', textBytes('beta'));
      c.equal(parseFrame(next).index, parseFrame(original).index + 1, 'new logical message takes the next index');
      c.equal((await sender.snapshot()).nextIndex, 2, 'sender did not reuse an index');
    },
  },
  {
    name: 'recovery',
    async run(c) {
      // Failed persistence commits nothing; retrying the identical ciphertext
      // succeeds. A late message also keeps its skipped key until commit.
      const store = new FlakyStore({fail: true});
      const {receiver} = await fixturePair(store);
      const frames = await sendFrames(4);

      await expectCode(receiver.receive(frames[0]), ERR.PERSISTENCE, 'first receive with failing store', c);
      c.equal((await receiver.snapshot()).nextIndex, 0, 'failed persistence does not advance chain');
      c.equal((await receiver.snapshot()).skippedCount, 0, 'failed persistence caches nothing');
      c.equal(store.failed, 1, 'the failure was actually simulated');

      store.fail = false;
      const retry = await receiver.receive(frames[0]);
      c.equal(bytesText(retry), 'text-0', 'retry of the same ciphertext succeeds');
      c.equal(store.saves, 1, 'exactly one commit after recovery');
      c.equal(store.data.nextIndex, 1, 'committed state advanced');

      // Late message: auth succeeds but persistence fails -> key must remain.
      await receiver.receive(frames[3]);
      const skippedBefore = (await receiver.snapshot()).skippedCount;
      store.fail = true;
      await expectCode(receiver.receive(frames[1]), ERR.PERSISTENCE, 'late message with failing store', c);
      c.equal((await receiver.snapshot()).skippedCount, skippedBefore, 'failed commit keeps the late skipped key');
      store.fail = false;
      const late = await receiver.receive(frames[1]);
      c.equal(bytesText(late), 'text-1', 'late message retry succeeds');
      c.equal((await receiver.snapshot()).skippedCount, skippedBefore - 1, 'late commit consumes exactly one key');

      // A forged late tag leaves its cached key in place.
      const forged = frames[2].slice();
      forged[forged.length - 1] ^= 0xff;
      await expectCode(receiver.receive(forged), ERR.AUTHENTICATION, 'forged late tag', c);
      c.equal((await receiver.snapshot()).skippedCount, skippedBefore - 1, 'forged late tag consumes no key');
    },
  },
];

export {checks};
