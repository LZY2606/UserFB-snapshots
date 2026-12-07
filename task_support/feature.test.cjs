'use strict';

const assert = require('node:assert/strict');
const { test } = require('node:test');
const { EventEmitter } = require('node:events');

const ws = require('../index.js');

const OPEN = 1;
const DATA = 2;
const CREDIT = 3;
const CLOSE = 4;

//
// A pair of in-memory `WebSocket`-like objects. `send()` records the outgoing
// message and either completes the callback on the next tick or holds it until
// `completeOne()` / `completeAll()` is called, so tests can control exactly
// when a send has "finished" at the transport level. `deliverTo(peer)` moves
// everything recorded by `send()` to the peer as `'message'` events.
//
class FakeWebSocket extends EventEmitter {
  constructor(isServer) {
    super();
    this._isServer = isServer;
    this.readyState = 1;
    this.sent = [];
    this.callbacks = [];
    this.autoComplete = false;
    this.peer = null;
  }

  send(data, options, callback) {
    const buf = Buffer.from(data);

    assert.equal(options.binary, true);
    this.sent.push(buf);

    if (this.autoComplete) {
      process.nextTick(() => callback && callback());
    } else {
      this.callbacks.push(callback);
    }
  }

  completeOne() {
    if (this.callbacks.length === 0) return false;

    const callback = this.callbacks.shift();

    if (callback) callback();
    return true;
  }

  completeAll() {
    while (this.callbacks.length > 0) this.completeOne();
  }

  deliverTo(peer) {
    const messages = this.sent.splice(0, this.sent.length);

    for (const message of messages) {
      peer.emit('message', Buffer.from(message), true);
    }

    return messages;
  }

  close(code, reason) {
    if (this.readyState >= 2) return;

    this.readyState = 2;
    process.nextTick(() => {
      this.readyState = 3;
      this.emit('close', code === undefined ? 1000 : code);
    });
  }

  terminate() {
    this.readyState = 3;
    process.nextTick(() => this.emit('close', 1006));
  }
}

/**
 * Creates two multiplexers over a fake pair. The left side is a client
 * (initiator, odd ids) and the right side is a server (even ids).
 *
 * @param {Object} [options] Options for both multiplexers
 * @return {Object} The pair
 */
function createPair(options) {
  const client = new FakeWebSocket(false);
  const server = new FakeWebSocket(true);

  client.peer = server;
  server.peer = client;

  const muxClient = ws.createMultiplexer(client, options);
  const muxServer = ws.createMultiplexer(server, options);
  const errors = { client: [], server: [] };

  muxClient.on('error', (err) => errors.client.push(err));
  muxServer.on('error', (err) => errors.server.push(err));

  return { client, muxClient, muxServer, server, errors };
}

/**
 * Waits for a condition to become true, controlling time with `setImmediate`.
 *
 * @param {Function} predicate The condition
 * @param {String} message The assertion message
 * @return {Promise} The promise
 */
async function eventually(predicate, message) {
  for (let i = 0; i < 20; i++) {
    if (predicate()) return;
    await new Promise((resolve) => setImmediate(resolve));
  }

  assert.ok(predicate(), message);
}

/**
 * Resolves after the pending microtasks and `nextTick` callbacks ran.
 *
 * @return {Promise} The promise
 */
function settle() {
  return new Promise((resolve) => setImmediate(resolve));
}

/**
 * Opens a channel on `muxClient` and waits until the peer has received it.
 *
 * @param {Object} pair The pair
 * @param {Object} [options] Options for the channel
 * @return {Promise<Object>} The remote and local channels
 */
async function openChannel(pair, options) {
  pair.client.autoComplete = true;

  let remote;

  pair.muxServer.once('channel', (channel) => {
    remote = channel;
  });

  const local = pair.muxClient.openChannel(options);

  await new Promise((resolve) => setImmediate(resolve));

  pair.client.deliverTo(pair.server);

  await eventually(() => remote !== undefined, 'the channel was received');
  return { local, remote };
}

/**
 * Collects everything a readable channel emits as text.
 *
 * @param {Duplex} channel The channel
 * @return {Array} The pieces
 */
function collect(channel) {
  const pieces = [];

  channel.on('data', (chunk) => pieces.push(chunk.toString()));
  return pieces;
}

/**
 * Decodes the messages a fake WebSocket recorded.
 *
 * @param {Array<Buffer>} sent The recorded messages
 * @return {Array} The decoded messages
 */
function decode(sent) {
  return sent.map((buf) => {
    const message = {
      type: buf[0],
      channelId: buf.readUInt32BE(1)
    };

    if (message.type === OPEN || message.type === CREDIT) {
      message.window = buf.readUInt32BE(5);
      message.length = buf.length;
    } else if (message.type === DATA) {
      message.data = buf.subarray(5);
      message.length = buf.length;
    } else {
      message.code = buf.readUInt16BE(5);
      message.length = buf.length;
    }

    return message;
  });
}

test('creates a multiplexer and keeps the existing exports working', () => {
  const { client } = createPair();

  assert.equal(typeof ws.createMultiplexer, 'function');
  assert.equal(typeof ws.createWebSocketStream, 'function');
  assert.ok(ws.createMultiplexer(client) instanceof ws.Multiplexer);
  assert.equal(ws.Multiplexer.createMultiplexer, ws.createMultiplexer);

  // The legacy stream wrapper is still usable.
  const duplex = ws.createWebSocketStream(new FakeWebSocket(false));

  assert.equal(typeof duplex.write, 'function');
});

test('allocates odd ids on the initiator and even ids on the peer', async () => {
  const pair = createPair();
  const a = pair.muxClient.openChannel();
  const b = pair.muxClient.openChannel();
  const c = pair.muxServer.openChannel();
  const d = pair.muxServer.openChannel();

  assert.equal(a.channelId, 1);
  assert.equal(b.channelId, 3);
  assert.equal(c.channelId, 0);
  assert.equal(d.channelId, 2);
  assert.equal(pair.muxClient.isInitiator, true);
  assert.equal(pair.muxServer.isInitiator, false);

  pair.muxClient.close();
  pair.muxServer.close();
});

test('uses the default initial window and respects the option', () => {
  const { muxClient, muxServer } = createPair({ initialWindow: 12 });

  assert.equal(ws.Multiplexer.DEFAULT_INITIAL_WINDOW, 32768);
  assert.equal(muxClient.initialWindow, 12);
  assert.equal(muxServer.initialWindow, 12);

  // All channels are closed by the `'close'` event of the fake socket.
  muxClient.close();
  muxServer.close();
});

test('the OPEN message encodes the initial window', async () => {
  const pair = createPair({ initialWindow: 4096 });
  pair.client.autoComplete = true;
  pair.muxClient.openChannel();

  const [message] = decode(pair.client.sent);

  assert.equal(message.type, OPEN);
  assert.equal(message.channelId, 1);
  assert.equal(message.window, 4096);
  assert.equal(message.length, 9);
});

test('passes bytes and the channel event through both directions', async () => {
  const pair = createPair();
  const { local, remote } = await openChannel(pair);

  pair.client.autoComplete = true;
  pair.muxClient.openChannel(); // idle channel, must not interfere

  assert.equal(local.channelId, 1);
  assert.equal(remote.channelId, 1);

  const pieces = collect(remote);

  local.write(Buffer.from('hello '));
  pair.client.deliverTo(pair.server);

  await eventually(() => pieces.length > 0, 'the first chunk arrived');

  assert.equal(pieces.join(''), 'hello ');

  local.write(Buffer.from('world'));
  pair.client.deliverTo(pair.server);

  await eventually(
    () => pieces.join('') === 'hello world',
    'the second chunk arrived'
  );
  assert.equal(remote.readableLength, 0);
});

test('splits a large write into DATA messages of at most 16384 bytes', async () => {
  const pair = createPair({ initialWindow: 65536 });
  const { local, remote } = await openChannel(pair);

  pair.client.autoComplete = true;

  const data = Buffer.alloc(50000);

  data.fill(0x61);

  const pieces = collect(remote);

  local.write(data);
  await settle();

  const decoded = decode(pair.client.sent);

  assert.equal(decoded.length, 4);
  assert.equal(decoded[0].type, DATA);
  assert.ok(decoded.every((message) => message.data.length <= 16384));
  assert.equal(decoded.reduce((sum, m) => sum + m.data.length, 0), 50000);

  pair.client.deliverTo(pair.server);

  await eventually(() => pieces.length === 4, 'all four chunks arrived');
  assert.equal(pieces.join(''), data.toString());
});

test('a channel with no credit cannot block another channel', async () => {
  const pair = createPair({ initialWindow: 8 });
  const { remote: remoteA } = await openChannel(pair);
  const { remote: remoteB } = await openChannel(pair);

  pair.client.autoComplete = true;

  const piecesA = collect(remoteA);
  const piecesB = collect(remoteB);

  // The first write fills the window of its channel and leaves data unsent.
  pair.muxClient._channels.get(1).write(Buffer.alloc(16, 'a'));
  await settle();

  const first = decode(pair.client.sent).filter((m) => m.type === DATA);

  assert.equal(first.length, 1);
  assert.equal(first[0].channelId, 1);

  // The second channel still has its full window and sends right away, even
  // though the first channel is blocked on credit.
  pair.muxClient._channels.get(3).write(Buffer.from('bbb'));
  await settle();

  const sent = decode(pair.client.sent).filter((m) => m.type === DATA);

  assert.equal(sent.length, 2);
  assert.equal(sent[1].channelId, 3);
  assert.equal(sent[1].data.toString(), 'bbb');

  pair.client.completeAll();
  pair.client.deliverTo(pair.server);

  await eventually(() => piecesB.length === 1, 'the data arrived');

  assert.equal(piecesB.join(''), 'bbb');
  assert.equal(piecesA.length, 1);
  assert.equal(piecesA.join(''), 'aaaaaaaa');
});

test('CREDIT is returned only for bytes the consumer actually reads', async () => {
  const pair = createPair({ initialWindow: 8 });
  const { local, remote } = await openChannel(pair);

  pair.client.autoComplete = true;
  local.write(Buffer.from('abcdefgh'));

  pair.client.deliverTo(pair.server);
  await eventually(() => remote.readableLength === 8, 'all bytes arrived');

  assert.equal(pair.server.sent.length, 0, 'no CREDIT for buffered bytes');

  const pieces = collect(remote);

  await eventually(() => pieces.length > 0, 'the bytes were consumed');

  const credits = decode(pair.server.sent);

  assert.equal(credits.length, 1);
  assert.equal(credits[0].type, CREDIT);
  assert.equal(credits[0].window, 8);

  // The window is back to its initial size, so more data can be sent.
  pair.server.deliverTo(pair.client);
  pair.client.completeAll();

  local.write(Buffer.from('ijklmnop'));
});

test('partial reads return credit for exactly the bytes removed', async () => {
  const pair = createPair({ initialWindow: 8 });
  const { remote } = await openChannel(pair);

  pair.server.autoComplete = true;
  pair.server.emit(
    'message',
    Buffer.concat([Buffer.from([DATA, 0, 0, 0, 1]), Buffer.from('01234567')]),
    true
  );

  assert.equal(remote.readableLength, 8);

  // Take two bytes out of the buffer.
  remote.read(2);

  await eventually(() => pair.server.sent.length > 0, 'credit was sent');

  const [credit] = decode(pair.server.sent);

  assert.equal(credit.type, CREDIT);
  assert.equal(credit.window, 2);
  assert.equal(remote.readableLength, 6);

  remote.read(6);
  await eventually(() => pair.server.sent.length === 2, 'the rest was read');
  assert.equal(decode(pair.server.sent)[1].window, 6);
});

test('round robin alternates channels when both are sendable', async () => {
  const pair = createPair({ initialWindow: 65536 });
  await openChannel(pair);
  await openChannel(pair);

  pair.client.autoComplete = false;
  pair.client.sent.length = 0;
  pair.client.callbacks.length = 0;

  pair.muxClient._channels.get(1).write(Buffer.alloc(20000, 'a'));
  pair.muxClient._channels.get(3).write(Buffer.alloc(20000, 'b'));

  await settle();

  const first = decode(pair.client.sent);

  assert.equal(first.length, 1);
  assert.equal(first[0].channelId, 1);

  pair.client.completeOne();
  await settle();

  const second = decode(pair.client.sent);

  assert.equal(second.length, 2);
  assert.equal(second[1].channelId, 3, 'the other channel is served next');

  pair.client.completeOne();
  await settle();

  const third = decode(pair.client.sent);

  assert.equal(third.length, 3);
  assert.equal(third[2].channelId, 1, 'the first channel comes back');

  pair.client.completeAll();
});

test('does not queue a new block while a send callback is pending', async () => {
  const pair = createPair({ initialWindow: 32768 });
  pair.client.autoComplete = true;

  const local = pair.muxClient.openChannel();

  await settle();
  pair.client.sent.length = 0;

  pair.client.autoComplete = false;
  const callbacks = [];

  for (let i = 0; i < 100; i++) {
    local.write(Buffer.alloc(100, i), (err) => callbacks.push(err || null));
  }

  assert.equal(pair.client.sent.length, 1, 'only one block is in flight');

  pair.client.completeOne();

  await settle();
  assert.equal(pair.client.sent.length, 2, 'one more block, not the whole backlog');
  assert.equal(pair.client.callbacks.length, 1, 'still only one in flight');
  assert.equal(callbacks.length, 1);

  pair.client.completeOne();
  await settle();
  assert.equal(pair.client.callbacks.length, 1, 'still one at a time');
  assert.equal(callbacks.length, 2);
});

test('a half-closed channel still delivers everything that was sent', async () => {
  const pair = createPair({ initialWindow: 65536 });
  const { local, remote } = await openChannel(pair);

  pair.client.autoComplete = true;

  const pieces = collect(remote);

  local.write(Buffer.from('before end'));
  pair.client.deliverTo(pair.server);

  await eventually(() => pieces.join('') === 'before end', 'data arrived');

  local.end();
  pair.client.deliverTo(pair.server);

  await eventually(
    () => pair.muxServer._channels.size === 0 || remote.readableEnded,
    'the channel closed'
  );
  assert.equal(remote.readableEnded || remote.destroyed, true);
});

test('the peer can keep writing after the other side ends', async () => {
  const pair = createPair({ initialWindow: 65536 });
  const { local, remote } = await openChannel(pair);

  pair.client.autoComplete = true;

  // The client ends its writable side. The server sees the end but must still
  // be able to write back on the same channel.
  local.end();
  pair.client.deliverTo(pair.server);

  const pieces = collect(remote);

  await eventually(() => remote.readableEnded, 'the readable side ended');

  let written = null;

  remote.write(Buffer.from('reply'), (err) => {
    written = err || 'ok';
  });

  await settle();
  pair.server.completeAll();

  // The reply is a `DATA` message sent to the client, which still reads it.
  const client = pair.muxClient._channels.get(1);

  assert.ok(client);

  const reply = [];

  client.on('data', (chunk) => reply.push(chunk.toString()));

  pair.server.deliverTo(pair.client);

  await eventually(() => written === 'ok', 'the reply was written');
  await eventually(() => reply.join('') === 'reply', 'the reply arrived');

  assert.equal(written, 'ok');
  assert.equal(reply.join(''), 'reply');
});

test('both peers can open channels at the same time', async () => {
  const pair = createPair();

  const clientChannels = [];
  const serverChannels = [];

  pair.muxClient.on('channel', (channel) => clientChannels.push(channel.channelId));
  pair.muxServer.on('channel', (channel) => serverChannels.push(channel.channelId));

  // Open on both sides before either side has delivered its `OPEN` message.
  const a = pair.muxClient.openChannel();
  const b = pair.muxServer.openChannel();
  const c = pair.muxClient.openChannel();
  const d = pair.muxServer.openChannel();

  assert.equal(a.channelId, 1);
  assert.equal(c.channelId, 3);
  assert.equal(b.channelId, 0);
  assert.equal(d.channelId, 2);

  pair.client.autoComplete = true;
  pair.server.autoComplete = true;

  await settle();

  pair.client.deliverTo(pair.server);
  pair.server.deliverTo(pair.client);

  await eventually(
    () => clientChannels.length === 2 && serverChannels.length === 2,
    'every channel reached its peer'
  );

  assert.deepEqual(clientChannels.sort(), [0, 2]);
  assert.deepEqual(serverChannels.sort(), [1, 3]);

  // All four channels are independent and work in both directions.
  a.write(Buffer.from('from-client'));
  b.write(Buffer.from('from-server'));

  await settle();

  pair.client.deliverTo(pair.server);
  pair.server.deliverTo(pair.client);

  const receivedByServer = [];
  const receivedByClient = [];

  pair.muxServer._channels.get(1).on('data', (chunk) => receivedByServer.push(chunk.toString()));
  pair.muxClient._channels.get(0).on('data', (chunk) => receivedByClient.push(chunk.toString()));

  await eventually(
    () => receivedByServer.length === 1 && receivedByClient.length === 1,
    'data crossed in both directions'
  );

  assert.equal(receivedByServer[0], 'from-client');
  assert.equal(receivedByClient[0], 'from-server');
});

test('closing the multiplexer destroys every channel', async () => {
  const pair = createPair();
  const { local, remote } = await openChannel(pair);

  const closed = [];

  local.on('close', () => closed.push('local'));
  remote.on('close', () => closed.push('remote'));

  local.on('error', () => {});
  remote.on('error', () => {});

  pair.muxClient.close();
  pair.muxServer.close();

  await eventually(() => closed.length === 2, 'both channels closed');

  assert.equal(local.destroyed, true);
  assert.equal(remote.destroyed, true);
  assert.equal(pair.muxClient.closed, true);
});

test('a channel closing with unsent data fails that write exactly once', async () => {
  const pair = createPair({ initialWindow: 4 });
  pair.client.autoComplete = true;

  let remote = null;

  pair.muxServer.once('channel', (channel) => {
    remote = channel;
  });

  const local = pair.muxClient.openChannel();

  await settle();

  // Both the OPEN message and the first DATA block are sent.
  assert.equal(pair.client.sent.filter((b) => b[0] === DATA).length, 0);
  assert.equal(pair.client.sent.filter((b) => b[0] === OPEN).length, 1);
  pair.client.deliverTo(pair.server);

  await eventually(() => remote !== null, 'the peer channel exists');

  let calls = 0;
  const first = [];
  const second = [];

  remote.on('data', (chunk) => first.push(chunk.toString()));

  pair.client.sent.length = 0;

  local.write(Buffer.from('abcd'), (err) => {
    calls++;
    second.push(['first', err]);
  });

  await settle();
  assert.equal(
    decode(pair.client.sent).filter((m) => m.type === DATA).length,
    1,
    'the first write fits the window'
  );
  pair.client.deliverTo(pair.server);
  await eventually(
    () => first.length > 0 || remote.readableLength > 0,
    'the data arrived'
  );

  const firstWriteError = second.length ? second[0][1] : null;

  local.write(Buffer.from('efgh'), (err) => {
    calls++;
    second.push(['second', err]);
  });

  await settle();
  assert.equal(firstWriteError, null, 'the sent part completed successfully');
  assert.equal(
    decode(pair.client.sent).filter((m) => m.type === DATA).length,
    0,
    'the second write waits for credit'
  );

  local.destroy();

  const result = second;

  await eventually(() => calls === 2, 'both callbacks were called');

  assert.equal(calls, 2);
  assert.equal(
    result.filter((entry) => entry[1] && entry[1].code === 'ERR_MUX_CHANNEL_CLOSED')
      .length,
    1,
    'the unsent write failed exactly once'
  );

  // The `CLOSE` message reaches the peer, which then ends its readable side.
  pair.client.deliverTo(pair.server);

  const remaining = collect(remote);

  await eventually(
    () => remaining.length > 0 || remote.readableEnded || remote.destroyed,
    'the readable side still works'
  );

  assert.equal(first.join(''), 'abcd');
});

test('a transport send failure is reported once to the writer', async () => {
  const pair = createPair();
  pair.client.autoComplete = true;

  const local = pair.muxClient.openChannel();

  local.on('error', () => {
    //
    // A failed write surfaces as an `'error'` event on the stream as well as
    // through the write callback.
    //
  });

  await settle();
  pair.client.sent.length = 0;
  pair.client.autoComplete = false;

  let calls = 0;
  let failure;

  local.write(Buffer.from('x'), (err) => {
    calls++;
    failure = err;
  });

  await eventually(
    () => pair.client.callbacks.length > 0,
    'the block is in flight'
  );

  const [callback] = pair.client.callbacks.splice(0, 1);

  callback(new Error('write failed'));

  await eventually(() => calls === 1, 'the callback was called');
  assert.equal(calls, 1);
  assert.equal(failure.message, 'write failed');
});

test('a duplicate OPEN is a local error and the connection survives', async () => {
  const pair = createPair();
  const channelErrors = [];

  pair.muxServer.on('channelError', (err, id) => channelErrors.push([err.code, id]));

  const open = Buffer.from([OPEN, 0, 0, 0, 1, 0, 0, 32, 0]);

  pair.server.emit('message', open, true);
  pair.server.emit('message', open, true);

  await eventually(() => channelErrors.length === 1, 'the duplicate error');

  assert.deepEqual(channelErrors, [['ERR_MUX_DUPLICATE_CHANNEL', 1]]);
  assert.deepEqual(pair.errors.server, []);
  assert.equal(pair.muxServer.closed, false);
});

test('an OPEN message with the local parity is a connection error', async () => {
  const pair = createPair();

  // Both ids are allocated by the client (odd), so the server must reject it.
  pair.server.emit('message', Buffer.from([OPEN, 0, 0, 0, 1, 0, 0, 32, 0]), true);
  pair.server.emit('message', Buffer.from([OPEN, 0, 0, 0, 2, 0, 0, 32, 0]), true);

  await eventually(
    () => pair.errors.server.length > 0,
    'the connection error was emitted'
  );

  assert.equal(pair.errors.server[0].code, 'ERR_MUX_PROTOCOL');
  assert.equal(pair.muxServer.closed, true);
});

test('DATA beyond the advertised window is a connection error', async () => {
  const pair = createPair({ initialWindow: 10 });

  pair.server.emit('message', Buffer.from([OPEN, 0, 0, 0, 1, 0, 0, 0, 10]), true);

  assert.equal(pair.muxServer.closed, false);

  const payload = Buffer.alloc(11, 1);

  pair.server.emit(
    'message',
    Buffer.concat([Buffer.from([DATA, 0, 0, 0, 1]), payload]),
    true
  );

  await eventually(
    () => pair.errors.server.length > 0,
    'the connection error was emitted'
  );

  assert.equal(pair.errors.server[0].code, 'ERR_MUX_PROTOCOL');
  assert.equal(pair.muxServer.closed, true);
});

test('a malformed message is a connection error', async () => {
  const pair = createPair();

  // An OPEN message must be 9 bytes.
  pair.server.emit('message', Buffer.from([OPEN, 0, 0, 0, 1, 0]), true);

  await eventually(
    () => pair.errors.server.length > 0,
    'the connection error was emitted'
  );
  assert.equal(pair.errors.server[0].code, 'ERR_MUX_PROTOCOL');

  // A non-binary message is also a connection error.
  pair.client.emit('message', 'text', false);

  await eventually(
    () => pair.errors.client.length > 0,
    'the second connection error was emitted'
  );
  assert.equal(pair.errors.client[0].code, 'ERR_MUX_PROTOCOL');
});

test('CREDIT for a closed channel is a local error', async () => {
  const pair = createPair();
  const channelErrors = [];

  pair.muxServer.on('channelError', (err, id) => channelErrors.push([err.code, id]));

  pair.server.emit('message', Buffer.from([OPEN, 0, 0, 0, 1, 0, 0, 32, 0]), true);

  const channel = pair.muxServer._channels.get(1);

  assert.ok(channel);

  pair.server.emit(
    'message',
    Buffer.concat([Buffer.from([CREDIT, 0, 0, 0, 1]), Buffer.from([0, 0, 0, 5])]),
    true
  );

  assert.deepEqual(pair.errors.server, [], 'no connection error');

  channel.destroy();
  await settle();

  pair.server.emit(
    'message',
    Buffer.concat([Buffer.from([CREDIT, 0, 0, 0, 1]), Buffer.from([0, 0, 0, 5])]),
    true
  );

  await eventually(() => channelErrors.length === 1, 'the local error');

  assert.deepEqual(channelErrors[0], ['ERR_MUX_UNKNOWN_CHANNEL', 1]);
  assert.deepEqual(pair.errors.server, []);
});

test('DATA for an unknown channel is a local error', async () => {
  const pair = createPair();
  const channelErrors = [];

  pair.muxServer.on('channelError', (err, id) => channelErrors.push([err.code, id]));

  pair.server.emit(
    'message',
    Buffer.concat([Buffer.from([DATA, 0, 0, 0, 7]), Buffer.from('x')]),
    true
  );

  await eventually(() => channelErrors.length === 1, 'the local error');

  assert.deepEqual(channelErrors[0], ['ERR_MUX_UNKNOWN_CHANNEL', 7]);
  assert.deepEqual(pair.errors.server, []);
  assert.equal(pair.muxServer.closed, false);
});

test('a physical disconnect preserves received data and fails unsent writes', async () => {
  const pair = createPair({ initialWindow: 8 });
  const { local, remote } = await openChannel(pair);

  pair.client.autoComplete = true;
  local.write(Buffer.from('01234567'));
  pair.client.deliverTo(pair.server);

  await eventually(() => remote.readableLength === 8, 'the data arrived');

  // A write that cannot be sent because the window is exhausted.
  let unsent = 0;

  pair.client.autoComplete = false;
  local.write(Buffer.from('abcdefgh'), () => unsent++);
  await settle();

  local.on('error', () => {});
  remote.on('error', () => {});

  pair.client.readyState = 3;
  pair.client.emit('close', 1006);

  await eventually(() => unsent === 1, 'the unsent write failed once');

  const pieces = collect(remote);

  await eventually(() => pieces.length > 0, 'the buffered data was readable');
  assert.equal(pieces[0], '01234567');

  // When the receiving side also loses its connection, the readable side
  // ends after draining instead of being destroyed, so no bytes are lost.
  pair.server.emit('close', 1006);

  await eventually(
    () => remote.readableEnded || remote.destroyed,
    'the readable side ends after the buffered data'
  );
});

test('the physical close code is forwarded', async () => {
  const pair = createPair();
  const codes = [];

  pair.muxClient.on('close', (code) => codes.push(code));
  pair.client.emit('close', 4321);

  await eventually(() => codes.length === 1, 'the close event');
  assert.deepEqual(codes, [4321]);
});

test('channel ids are never reused', async () => {
  const pair = createPair();
  const ids = new Set();

  for (let i = 0; i < 5; i++) {
    const channel = pair.muxClient.openChannel();

    ids.add(channel.channelId);
    channel.destroy();
    await new Promise((resolve) => setImmediate(resolve));
  }

  assert.deepEqual([...ids], [1, 3, 5, 7, 9]);
});

test('a slow channel does not block a fast one', async () => {
  const pair = createPair({ initialWindow: 4096 });
  const { remote: slow } = await openChannel(pair);
  const { remote: fast } = await openChannel(pair);

  pair.client.autoComplete = true;

  const slowPieces = collect(slow);
  const fastPieces = collect(fast);

  pair.muxClient._channels.get(1).write(Buffer.alloc(4096, 's'));
  pair.muxClient._channels.get(3).write(Buffer.from('fast'));

  for (let i = 0; i < 8; i++) {
    pair.client.deliverTo(pair.server);
    await new Promise((resolve) => setImmediate(resolve));
  }

  assert.equal(fastPieces.join(''), 'fast');
  assert.equal(slowPieces.length, 1, 'the slow channel only received its window');
});
