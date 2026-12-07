'use strict';

const { EventEmitter } = require('node:events');
const ws = require('../../index.js');

//
// A `WebSocket`-shaped pair that lives entirely in memory. `send()` queues the
// message and a timer delivers it to the peer, so the example exercises the
// real multiplexer code without a server or a network.
//
class MemoryWebSocket extends EventEmitter {
  constructor(isServer) {
    super();
    this._isServer = isServer;
    this.readyState = 1;
    this._peer = null;
    this._queue = [];
  }

  send(data, options, callback) {
    const buf = Buffer.from(data);

    this._queue.push(buf);
    setTimeout(() => {
      while (this._queue.length > 0) {
        this._peer.emit('message', this._queue.shift(), true);
      }
      if (callback) callback();
    }, 1);
  }

  close(code) {
    if (this.readyState >= 2) return;
    this.readyState = 3;
    setTimeout(() => this.emit('close', code === undefined ? 1000 : code), 1);
  }

  terminate() {
    this.readyState = 3;
    setTimeout(() => this.emit('close', 1006), 1);
  }
}

async function waitFor(predicate) {
  while (!predicate()) {
    await new Promise((resolve) => setTimeout(resolve, 1));
  }
}

async function main() {
  const clientSocket = new MemoryWebSocket(false);
  const serverSocket = new MemoryWebSocket(true);

  clientSocket._peer = serverSocket;
  serverSocket._peer = clientSocket;

  const client = ws.createMultiplexer(clientSocket);
  const server = ws.createMultiplexer(serverSocket);

  const channels = new Map();

  server.on('channel', (channel) => channels.set(channel.channelId, channel));
  server.on('error', (err) => console.error('server multiplexer:', err.message));
  client.on('error', (err) => console.error('client multiplexer:', err.message));

  const slowPayload = 'The slow stream is read one byte at a time, slowly.';
  const fastPayload = 'The fast stream is delivered immediately.';

  const slow = client.openChannel();
  const fast = client.openChannel();

  slow.end(slowPayload);
  fast.end(fastPayload);

  await waitFor(() => channels.size === 2);

  const slowStream = channels.get(slow.channelId);
  const fastStream = channels.get(fast.channelId);

  const started = Date.now();

  //
  // The fast stream is consumed as soon as possible. The slow stream is read
  // one byte at a time with a pause between reads. Both flows share the same
  // multiplexed connection: the slow reader must not hold the fast one back.
  //
  let fastElapsed = 0;

  const fastDone = new Promise((resolve) => {
    const parts = [];

    fastStream.on('data', (chunk) => parts.push(chunk));
    fastStream.on('end', () => {
      fastElapsed = Date.now() - started;
      resolve(parts.join(''));
    });
  });

  const slowDone = new Promise((resolve) => {
    const parts = [];
    let index = 0;

    const step = () => {
      if (index >= Buffer.byteLength(slowPayload)) {
        resolve(parts.join(''));
        return;
      }

      const chunk = slowStream.read(1);

      if (chunk !== null) {
        parts.push(chunk.toString());
        index++;
      }

      setTimeout(step, 25);
    };

    slowStream.on('readable', () => {});
    step();
  });

  const [fastResult, slowResult] = await Promise.all([fastDone, slowDone]);

  console.log(`fast stream finished after ${fastElapsed} ms`);
  console.log(`slow stream finished after ${Date.now() - started} ms`);

  if (fastResult !== fastPayload || slowResult !== slowPayload) {
    console.error('FAIL: payload mismatch');
    process.exitCode = 1;
  } else {
    console.log('OK: both streams delivered their payloads');
  }

  client.close();
  server.close();
}

main().catch((err) => {
  console.error(err);
  process.exitCode = 1;
});
