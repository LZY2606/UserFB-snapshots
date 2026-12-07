'use strict';

const { EventEmitter } = require('events');
const { Duplex } = require('stream');

//
// Message types of the multiplexing protocol. A protocol message is a single
// complete binary WebSocket message.
//
//   OPEN   [1][channel id: u32][window: u32]
//   DATA   [2][channel id: u32][data]
//   CREDIT [3][channel id: u32][amount: u32]
//   CLOSE  [4][channel id: u32][code: u16]
//
const OPEN = 1;
const DATA = 2;
const CREDIT = 3;
const CLOSE = 4;

const DEFAULT_INITIAL_WINDOW = 32768;
const MAX_DATA_SIZE = 16384;
const MAX_CHANNEL_ID = 0xffffffff;

const kChannelClosed = Symbol('kChannelClosed');
const kChannelId = Symbol('kChannelId');
const kInSendQueue = Symbol('kInSendQueue');
const kLocalClosed = Symbol('kLocalClosed');
const kMultiplexer = Symbol('kMultiplexer');
const kReceiveWindow = Symbol('kReceiveWindow');
const kRemoteClosed = Symbol('kRemoteClosed');
const kSendInFlight = Symbol('kSendInFlight');
const kSendWindow = Symbol('kSendWindow');
const kSentClose = Symbol('kSentClose');
const kWrite = Symbol('kWrite');

/**
 * Builds a message that carries a window size (`OPEN` or `CREDIT`).
 *
 * @param {Number} type The message type
 * @param {Number} channelId The channel id
 * @param {Number} window The window size in bytes
 * @return {Buffer} The message
 * @private
 */
function buildWindowMessage(type, channelId, window) {
  const buf = Buffer.allocUnsafe(9);

  buf[0] = type;
  buf.writeUInt32BE(channelId, 1);
  buf.writeUInt32BE(window, 5);
  return buf;
}

/**
 * Builds a `CLOSE` message.
 *
 * @param {Number} channelId The channel id
 * @param {Number} code The close code
 * @return {Buffer} The message
 * @private
 */
function buildCloseMessage(channelId, code) {
  const buf = Buffer.allocUnsafe(7);

  buf[0] = CLOSE;
  buf.writeUInt32BE(channelId, 1);
  buf.writeUInt16BE(code, 5);
  return buf;
}

/**
 * Builds a `DATA` message.
 *
 * @param {Number} channelId The channel id
 * @param {Buffer} chunk The data
 * @return {Buffer} The message
 * @private
 */
function buildDataMessage(channelId, chunk) {
  const buf = Buffer.allocUnsafe(5 + chunk.length);

  buf[0] = DATA;
  buf.writeUInt32BE(channelId, 1);
  chunk.copy(buf, 5);
  return buf;
}

/**
 * Creates an error with a code.
 *
 * @param {String} code The error code
 * @param {String} message The error message
 * @return {Error} The error
 * @private
 */
function createError(code, message) {
  const err = new Error(message);

  err.code = code;
  return err;
}

/**
 * Creates the error used for a channel that is closed before all of its data
 * was sent.
 *
 * @return {Error} The error
 * @private
 */
function channelClosedError() {
  return createError(
    'ERR_MUX_CHANNEL_CLOSED',
    'The channel was closed before all data was sent'
  );
}

/**
 * Creates the error used when the physical connection is gone.
 *
 * @return {Error} The error
 * @private
 */
function connectionClosedError() {
  return createError(
    'ERR_MUX_CONNECTION_CLOSED',
    'The connection was closed'
  );
}

/**
 * Sends a complete binary WebSocket message. The callback is called when the
 * underlying WebSocket has written the message out.
 *
 * @param {WebSocket} ws The underlying `WebSocket`
 * @param {Buffer} buf The message
 * @param {Function} callback The callback
 * @private
 */
function sendMessage(ws, buf, callback) {
  let called = false;
  let synchronous = true;

  const done = (err) => {
    if (called) return;
    called = true;
    err = err || null;

    if (synchronous) {
      process.nextTick(callback, err);
    } else {
      callback(err);
    }
  };

  try {
    ws.send(buf, { binary: true, compress: false }, done);
  } catch (err) {
    done(err);
  }

  synchronous = false;
}

/**
 * Tells whether a channel can send a `DATA` message right now.
 *
 * @param {Duplex} channel The channel
 * @return {Boolean} Whether the channel is sendable
 * @private
 */
function isSendable(channel) {
  return (
    !channel.destroyed &&
    !channel[kChannelClosed] &&
    !channel[kLocalClosed] &&
    !channel[kSendInFlight] &&
    channel[kWrite] !== null &&
    channel[kSendWindow] > 0
  );
}

/**
 * Creates a multiplexed channel, a `Duplex` stream whose readable and writable
 * sides are carried by the parent multiplexer.
 *
 * @param {Multiplexer} mux The multiplexer
 * @param {Number} id The channel id
 * @param {Number} sendWindow The initial send window
 * @param {Object} [options] The options for the `Duplex` constructor
 * @return {Duplex} The channel
 * @private
 */
function createChannel(mux, id, sendWindow, options) {
  const channel = new Duplex({
    ...options,
    autoDestroy: false,
    emitClose: false,
    objectMode: false,
    readableObjectMode: false,
    writableObjectMode: false
  });

  let pushed = 0;
  let credited = 0;
  let creditScheduled = false;

  channel[kChannelClosed] = false;
  channel[kChannelId] = id;
  channel[kInSendQueue] = false;
  channel[kLocalClosed] = false;
  channel[kMultiplexer] = mux;
  channel[kReceiveWindow] = mux.initialWindow;
  channel[kRemoteClosed] = false;
  channel[kSendInFlight] = false;
  channel[kSendWindow] = sendWindow;
  channel[kSentClose] = false;
  channel[kWrite] = null;

  Object.defineProperty(channel, 'channelId', {
    configurable: false,
    enumerable: true,
    get() {
      return channel[kChannelId];
    }
  });

  //
  // Data is pushed to the readable side as messages arrive. Flow control is
  // enforced with the receive window, not by pausing the underlying socket, so
  // a slow consumer of a channel cannot stall the other channels.
  //
  channel._read = function read() {};

  //
  // `CREDIT` is sent only for bytes that the consumer actually removed from
  // the readable side of the channel. Those bytes are counted as
  // `pushed - readableLength` after the synchronous work of the current tick,
  // which works the same whether the consumer uses `read()`, the `'data'`
  // event, `pipe()` or async iteration.
  //
  function updateCredit() {
    creditScheduled = false;

    if (channel[kChannelClosed]) return;

    const consumed = pushed - channel.readableLength;

    if (consumed <= credited) return;

    const delta = consumed - credited;

    credited = consumed;
    mux._onRead(channel, delta);
  }

  function scheduleCredit() {
    if (!creditScheduled) {
      creditScheduled = true;
      process.nextTick(updateCredit);
    }
  }

  const read = channel.read;

  channel.read = function readWithCredit(size) {
    const chunk = read.call(this, size);

    scheduleCredit();
    return chunk;
  };

  const emit = channel.emit;

  channel.emit = function emitWithCredit(event, ...args) {
    const result = Reflect.apply(emit, this, [event, ...args]);

    if (event === 'data' || event === 'readable') scheduleCredit();
    return result;
  };

  channel.push = function pushWithCounter(chunk, encoding) {
    if (chunk !== null && chunk !== undefined) {
      pushed +=
        typeof chunk === 'string' ? Buffer.byteLength(chunk) : chunk.length;
    }

    return Duplex.prototype.push.call(this, chunk, encoding);
  };

  channel._write = function write(chunk, encoding, callback) {
    if (channel[kChannelClosed] || channel[kLocalClosed]) {
      process.nextTick(
        callback,
        createError(
          'ERR_MUX_CHANNEL_CLOSED',
          'The channel is closed and cannot accept more data'
        )
      );
      return;
    }

    const data = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk, encoding);

    channel[kWrite] = { callback, data, done: false, offset: 0 };

    if (data.length === 0) {
      const record = channel[kWrite];

      channel[kWrite] = null;
      record.done = true;
      process.nextTick(callback);
      return;
    }

    mux._enqueue(channel);
  };

  //
  // `end()` of the writable side sends `CLOSE`. Node.js calls `_final()` only
  // once all writes have completed, so every byte written before `end()` has
  // been sent by then. The readable side stays open: the peer may still send
  // data, and bytes already received stay readable until the peer ends too.
  //
  channel._final = function final(callback) {
    if (!channel[kChannelClosed] && !channel[kLocalClosed]) {
      channel[kLocalClosed] = true;
      mux._sendClose(channel, mux._closeCode);
    }

    callback();
  };

  channel.once('finish', function finish() {
    mux._maybeFinishChannel(channel);
  });

  channel._destroy = function destroy(err, callback) {
    const mux = channel[kMultiplexer];

    if (!channel[kChannelClosed]) {
      channel[kChannelClosed] = true;

      //
      // A local destroy without a prior `end()` still tells the peer that the
      // channel is gone, unless the connection itself is already gone.
      //
      if (!channel[kLocalClosed]) {
        channel[kLocalClosed] = true;
        mux._sendClose(channel, mux._closeCode);
      }

      mux._failWrite(channel, err || channelClosedError());
      mux._removeChannel(channel);
    }

    callback(null);

    process.nextTick(function emitClose() {
      channel.emit('close');
    });
  };

  channel.once('end', function end() {
    //
    // The readable side has been fully consumed and ended. The channel can be
    // torn down when its writable side is also finished, or when the whole
    // connection is gone. A channel that the peer only half-closed stays open
    // so that this side can keep writing.
    //
    if (channel[kRemoteClosed] && (channel.writableFinished || mux.closed)) {
      channel.destroy();
    }
  });

  return channel;
}

/**
 * A multiplexer of logical byte streams over a single `WebSocket`.
 *
 * Each logical stream is a `Duplex`: bytes written to it are sent as `DATA`
 * messages and bytes received for it are pushed to its readable side.
 *
 * Events:
 *
 * - `'channel'` is emitted with the `Duplex` of a channel opened by the peer.
 * - `'channelError'` is emitted with an `Error` and a channel id when a
 *   message about an unknown, duplicate or closed channel is received. The
 *   rest of the connection keeps working.
 * - `'error'` is emitted when a message breaks the protocol or when the
 *   underlying connection fails.
 * - `'close'` is emitted when the multiplexer is closed.
 *
 * @public
 */
class Multiplexer extends EventEmitter {
  /**
   * Creates a `Multiplexer` instance.
   *
   * @param {WebSocket} ws The `WebSocket` to multiplex
   * @param {Object} [options] Options object
   * @param {Number} [options.initialWindow=32768] The initial receive window,
   *     in bytes
   * @param {Boolean} [options.initiator] Whether this peer allocates odd
   *     channel ids. Defaults to `true` for a client and `false` for a server
   * @public
   */
  constructor(ws, options) {
    super();

    if (ws === null || typeof ws !== 'object') {
      throw new TypeError('The "ws" argument must be a WebSocket');
    }

    const opts = options || {};
    const initialWindow =
      opts.initialWindow === undefined
        ? DEFAULT_INITIAL_WINDOW
        : opts.initialWindow;

    if (
      typeof initialWindow !== 'number' ||
      !Number.isFinite(initialWindow) ||
      initialWindow < 0 ||
      initialWindow > MAX_CHANNEL_ID
    ) {
      throw new RangeError('The "initialWindow" option is out of range');
    }

    this._ws = ws;
    this._initialWindow = initialWindow;
    this._isInitiator =
      opts.initiator === undefined
        ? ws._isServer !== true
        : Boolean(opts.initiator);
    this._closeCode = 1000;
    this._closed = false;
    this._channels = new Map();
    this._sendQueue = [];
    this._sending = false;
    this._pumping = false;
    this._nextChannelId = this._isInitiator ? 1 : 0;

    this._onMessage = this._onMessage.bind(this);
    this._onWssClose = this._onWssClose.bind(this);
    this._onWssError = this._onWssError.bind(this);
    this._onSignalError = this._onSignalError.bind(this);

    ws.on('message', this._onMessage);
    ws.on('close', this._onWssClose);
    ws.on('error', this._onWssError);
  }

  /**
   * The initial receive window, in bytes.
   *
   * @type {Number}
   * @public
   */
  get initialWindow() {
    return this._initialWindow;
  }

  /**
   * Whether this peer allocates odd channel ids.
   *
   * @type {Boolean}
   * @public
   */
  get isInitiator() {
    return this._isInitiator;
  }

  /**
   * Whether the multiplexer is closed.
   *
   * @type {Boolean}
   * @public
   */
  get closed() {
    return this._closed;
  }

  /**
   * Opens a new logical channel.
   *
   * @param {Object} [options] The options for the `Duplex` constructor
   * @return {Duplex} The channel
   * @public
   */
  openChannel(options) {
    if (this._closed) {
      throw createError(
        'ERR_MUX_CONNECTION_CLOSED',
        'The connection is closed and no channel can be opened'
      );
    }

    const id = this._allocChannelId();
    const channel = createChannel(this, id, this._initialWindow, options);

    this._channels.set(id, channel);

    //
    // `OPEN` advertises the receive window of this peer. Both peers are
    // expected to use the same `initialWindow`, so the two directions start
    // with the same amount of credit.
    //
    sendMessage(
      this._ws,
      buildWindowMessage(OPEN, id, this._initialWindow),
      this._onSignalError
    );

    return channel;
  }

  /**
   * Closes the multiplexer and destroys all the channels.
   *
   * @public
   */
  close() {
    if (this._closed) return;

    this._closed = true;
    this._removeListeners();

    const err = connectionClosedError();
    const channels = [...this._channels.values()];

    this._channels.clear();
    this._sendQueue.length = 0;

    for (const channel of channels) {
      if (!channel.destroyed) channel.destroy(err);
    }

    this.emit('close');
  }

  /**
   * Allocates a channel id. Odd ids are used by the initiator and even ids by
   * the other peer. Ids are never reused for the lifetime of the connection.
   *
   * @return {Number} The channel id
   * @private
   */
  _allocChannelId() {
    const id = this._nextChannelId;

    if (id > MAX_CHANNEL_ID) {
      throw createError(
        'ERR_MUX_CHANNEL_ID_EXHAUSTED',
        'No channel id is available on this connection'
      );
    }

    this._nextChannelId += 2;
    return id;
  }

  /**
   * Handles an inbound message.
   *
   * A message that breaks the format is a connection error: the multiplexer is
   * torn down and an `'error'` event is emitted. A well-formed message that
   * refers to an unknown, duplicate or closed channel is a local channel error
   * and leaves the rest of the connection working.
   *
   * @param {*} data The message
   * @param {Boolean} isBinary Whether the message is binary
   * @private
   */
  _onMessage(data, isBinary) {
    if (this._closed) return;

    if (!isBinary) {
      this._connectionError('The multiplexer received a non binary message');
      return;
    }

    if (!Buffer.isBuffer(data)) {
      //
      // Depending on `binaryType` the message may be an `ArrayBuffer`, an
      // array of fragments or a `Blob`. Normalize it to a `Buffer`.
      //
      if (Array.isArray(data)) data = Buffer.concat(data);
      else if (data instanceof ArrayBuffer) data = Buffer.from(data);
      else if (ArrayBuffer.isView(data)) {
        data = Buffer.from(data.buffer, data.byteOffset, data.byteLength);
      } else {
        this._connectionError(
          'The multiplexer received a message it cannot read'
        );
        return;
      }
    }

    if (data.length === 0) {
      this._connectionError('The multiplexer received an empty message');
      return;
    }

    const type = data[0];

    if (type === OPEN || type === CREDIT) {
      if (data.length !== 9) {
        this._connectionError(
          'The multiplexer received a malformed OPEN or CREDIT message'
        );
        return;
      }
    } else if (type === CLOSE) {
      if (data.length !== 7) {
        this._connectionError(
          'The multiplexer received a malformed CLOSE message'
        );
        return;
      }
    } else if (type !== DATA) {
      this._connectionError(
        'The multiplexer received a message with an unknown type'
      );
      return;
    }

    const id = data.readUInt32BE(1);

    if (type === OPEN) {
      this._onOpen(id, data.readUInt32BE(5));
    } else if (type === DATA) {
      this._onData(id, data.subarray(5));
    } else if (type === CREDIT) {
      this._onCredit(id, data.readUInt32BE(5));
    } else {
      this._onRemoteClose(id, data.readUInt16BE(5));
    }
  }

  /**
   * Handles an inbound `OPEN` message.
   *
   * Every `OPEN` message must use an id owned by the peer. An id owned by this
   * peer breaks the protocol and tears the connection down. A duplicate `OPEN`
   * for a channel that is already open is a local channel error.
   *
   * @param {Number} id The channel id
   * @param {Number} window The initial send window
   * @private
   */
  _onOpen(id, window) {
    const peerUsesOdd = !this._isInitiator;
    const peerId = peerUsesOdd ? id % 2 === 1 : id % 2 === 0;

    if (!peerId) {
      this._connectionError(
        `The multiplexer received an OPEN message with the local channel id ${id}`
      );
      return;
    }

    if (this._channels.has(id)) {
      //
      // A duplicate `OPEN` message is a local channel error. It neither
      // replaces the existing channel nor invalidates the connection.
      //
      this.emit(
        'channelError',
        createError(
          'ERR_MUX_DUPLICATE_CHANNEL',
          `The channel ${id} is already open`
        ),
        id
      );
      return;
    }

    const channel = createChannel(this, id, window, undefined);

    this._channels.set(id, channel);
    this.emit('channel', channel);
  }

  /**
   * Handles an inbound `DATA` message.
   *
   * @param {Number} id The channel id
   * @param {Buffer} chunk The data
   * @private
   */
  _onData(id, chunk) {
    const channel = this._channels.get(id);

    if (channel === undefined) {
      this.emit(
        'channelError',
        createError(
          'ERR_MUX_UNKNOWN_CHANNEL',
          `The multiplexer received DATA for the unknown channel ${id}`
        ),
        id
      );
      return;
    }

    if (channel[kChannelClosed] || channel[kRemoteClosed]) return;

    if (chunk.length > channel[kReceiveWindow]) {
      this._connectionError(
        `The peer of the channel ${id} exceeded its send window`
      );
      return;
    }

    channel[kReceiveWindow] -= chunk.length;

    if (chunk.length > 0) channel.push(chunk);
  }

  /**
   * Handles an inbound `CREDIT` message.
   *
   * `CREDIT` is only valid for an open channel. Credit for a channel whose
   * writable side ended locally is accepted but cannot be used, because no
   * more data can be written. Credit for a fully closed channel is a local
   * channel error.
   *
   * @param {Number} id The channel id
   * @param {Number} amount The number of bytes
   * @private
   */
  _onCredit(id, amount) {
    const channel = this._channels.get(id);

    if (channel === undefined) {
      this.emit(
        'channelError',
        createError(
          'ERR_MUX_UNKNOWN_CHANNEL',
          `The multiplexer received CREDIT for the unknown channel ${id}`
        ),
        id
      );
      return;
    }

    //
    // `CREDIT` for a channel that has been destroyed is a local channel
    // error. `CREDIT` for a channel whose writable side ended locally is
    // expected: the peer may be reading data that was sent before the
    // `CLOSE`, but the credit cannot be used anymore.
    //
    if (channel[kChannelClosed]) {
      this.emit(
        'channelError',
        createError(
          'ERR_MUX_CHANNEL_CLOSED',
          `The multiplexer received CREDIT for the closed channel ${id}`
        ),
        id
      );
      return;
    }

    channel[kSendWindow] += amount;

    if (!channel[kLocalClosed]) this._enqueue(channel);
  }

  /**
   * Handles an inbound `CLOSE` message.
   *
   * After a graceful `CLOSE` the readable side keeps returning everything that
   * was received before it, and then ends. A non-zero close code is a channel
   * error.
   *
   * @param {Number} id The channel id
   * @param {Number} code The close code
   * @private
   */
  _onRemoteClose(id, code) {
    const channel = this._channels.get(id);

    if (channel === undefined) {
      this.emit(
        'channelError',
        createError(
          'ERR_MUX_UNKNOWN_CHANNEL',
          `The multiplexer received CLOSE for the unknown channel ${id}`
        ),
        id
      );
      return;
    }

    if (channel[kRemoteClosed] || channel[kChannelClosed]) return;

    channel[kRemoteClosed] = true;

    if (code === 1000) {
      channel.push(null);
    } else {
      this._destroyChannel(
        channel,
        createError(
          'ERR_MUX_CHANNEL_CLOSED',
          `The channel ${id} was closed by the peer with the code ${code}`
        )
      );
    }
  }

  /**
   * Handles bytes taken from a channel by its consumer and returns the
   * corresponding `CREDIT`.
   *
   * @param {Duplex} channel The channel
   * @param {Number} length The number of bytes taken
   * @private
   */
  _onRead(channel, length) {
    if (this._closed || channel[kChannelClosed]) return;

    channel[kReceiveWindow] += length;

    //
    // Once the readable side has ended no more `DATA` can arrive for this
    // channel, so there is no point in returning credit. Note that
    // `kRemoteClosed` only means the peer ended its writable side, which is
    // exactly when no further `DATA` is expected.
    //
    if (channel[kRemoteClosed] || channel.readableEnded) return;

    sendMessage(
      this._ws,
      buildWindowMessage(CREDIT, channel[kChannelId], length),
      this._onSignalError
    );
  }

  /**
   * Adds a sendable channel to the send queue.
   *
   * @param {Duplex} channel The channel
   * @private
   */
  _enqueue(channel) {
    if (channel[kInSendQueue] || !isSendable(channel)) return;

    channel[kInSendQueue] = true;
    this._sendQueue.push(channel);
    this._pump();
  }

  /**
   * Sends at most one `DATA` message per sendable channel, in round-robin
   * order, and never more than one message at a time overall. A channel whose
   * send window is exhausted or whose previous message is still being written
   * is skipped and cannot block the other channels.
   *
   * @private
   */
  _pump() {
    if (this._pumping) return;

    this._pumping = true;

    try {
      while (!this._sending && !this._closed && this._sendQueue.length > 0) {
        const channel = this._sendQueue.shift();

        channel[kInSendQueue] = false;

        if (!isSendable(channel)) continue;

        this._sendBlock(channel);
        break;
      }
    } finally {
      this._pumping = false;
    }
  }

  /**
   * Sends one `DATA` message for a channel.
   *
   * @param {Duplex} channel The channel
   * @private
   */
  _sendBlock(channel) {
    const record = channel[kWrite];
    const id = channel[kChannelId];
    const size = Math.min(
      record.data.length - record.offset,
      channel[kSendWindow],
      MAX_DATA_SIZE
    );
    const chunk = record.data.subarray(record.offset, record.offset + size);

    channel[kSendWindow] -= size;
    channel[kSendInFlight] = true;
    this._sending = true;

    sendMessage(this._ws, buildDataMessage(id, chunk), (err) => {
      channel[kSendInFlight] = false;
      this._sending = false;

      //
      // The write may have been failed (channel destroyed) or completed by
      // another path while the message was being written. In both cases the
      // record is done and the callback has been called exactly once.
      //
      if (record.done || channel[kWrite] !== record) {
        this._pump();
        return;
      }

      if (err) {
        channel[kSendWindow] += size;
        record.done = true;
        channel[kWrite] = null;
        record.callback(err);
      } else {
        record.offset += size;

        if (record.offset >= record.data.length) {
          record.done = true;
          channel[kWrite] = null;
          record.callback();
        }
      }

      this._enqueue(channel);
      this._pump();
    });
  }

  /**
   * Fails the write in progress on a channel, if any. The callback of that
   * write is called exactly once.
   *
   * @param {Duplex} channel The channel
   * @param {Error} err The error
   * @private
   */
  _failWrite(channel, err) {
    const record = channel[kWrite];

    if (record === null || record.done) return;

    record.done = true;
    channel[kWrite] = null;
    record.callback(err);
  }

  /**
   * Sends a `CLOSE` message for a channel.
   *
   * @param {Duplex} channel The channel
   * @param {Number} code The close code
   * @private
   */
  _sendClose(channel, code) {
    if (channel[kSentClose] || this._closed) return;

    channel[kSentClose] = true;
    sendMessage(
      this._ws,
      buildCloseMessage(channel[kChannelId], code),
      this._onSignalError
    );
  }

  /**
   * Removes a channel from the multiplexer.
   *
   * @param {Duplex} channel The channel
   * @private
   */
  _removeChannel(channel) {
    this._channels.delete(channel[kChannelId]);

    if (channel[kInSendQueue]) {
      const index = this._sendQueue.indexOf(channel);

      if (index !== -1) this._sendQueue.splice(index, 1);
      channel[kInSendQueue] = false;
    }
  }

  /**
   * Destroys a channel and removes it from the multiplexer.
   *
   * @param {Duplex} channel The channel
   * @param {Error} [err] The error to destroy the channel with
   * @private
   */
  _destroyChannel(channel, err) {
    this._removeChannel(channel);

    if (channel[kChannelClosed]) {
      if (!channel.destroyed) channel.destroy();
      return;
    }

    channel[kChannelClosed] = true;

    if (!channel[kLocalClosed]) {
      channel[kLocalClosed] = true;
      this._sendClose(channel, this._closeCode);
    }

    this._failWrite(channel, err || channelClosedError());

    if (!channel.destroyed) channel.destroy(err);
  }

  /**
   * Destroys a channel once both directions are finished.
   *
   * @param {Duplex} channel The channel
   * @private
   */
  _maybeFinishChannel(channel) {
    if (
      !channel[kChannelClosed] &&
      channel.readableEnded &&
      channel.writableFinished
    ) {
      this._destroyChannel(channel);
    }
  }

  /**
   * Emits a connection error and tears the multiplexer down.
   *
   * @param {String} message The error message
   * @private
   */
  _connectionError(message) {
    if (this._closed) return;

    const err = createError('ERR_MUX_PROTOCOL', message);

    this.close();
    this.emit('error', err);

    try {
      if (this._ws.readyState === 1) {
        this._ws.close(1002, 'Multiplexer protocol error');
      }
    } catch {
      // Ignore errors while tearing down a broken connection.
    }
  }

  /**
   * Shuts every channel down after the physical connection is gone.
   *
   * Bytes that were already received stay readable: the readable side of each
   * channel is ended, not destroyed. Writes that have not been sent yet fail
   * with `err`. The channels are destroyed once they are drained.
   *
   * @param {Error} err The error passed to the pending write callbacks
   * @private
   */
  _shutdown(err) {
    const channels = [...this._channels.values()];

    this._channels.clear();
    this._sendQueue.length = 0;

    for (const channel of channels) {
      channel[kRemoteClosed] = true;
      this._failWrite(channel, err);

      if (channel.destroyed) continue;

      //
      // Everything that was received before the connection went away stays
      // readable, then the readable side ends. The channel is not destroyed
      // here: `destroy()` would discard the bytes that are still buffered. The
      // `'end'` listener destroys the channel once it is drained.
      //
      if (!channel.readableEnded) channel.push(null);
    }
  }

  /**
   * Handles the `'close'` event of the underlying `WebSocket`.
   *
   * @param {Number} code The close code
   * @private
   */
  _onWssClose(code) {
    if (this._closed) return;

    this._closed = true;
    this._removeListeners();
    this._shutdown(connectionClosedError());
    this.emit('close', code);
  }

  /**
   * Handles the `'error'` event of the underlying `WebSocket`.
   *
   * @param {Error} err The error
   * @private
   */
  _onWssError(err) {
    if (this._closed) return;

    this._closed = true;
    this._removeListeners();
    this._shutdown(err);
    this.emit('error', err);
  }

  /**
   * Handles the failure of an internal send operation.
   *
   * @param {Error} err The error
   * @private
   */
  _onSignalError(err) {
    if (this._closed || err === null) return;

    this._onWssError(err);
  }

  /**
   * Removes the listeners attached to the underlying `WebSocket`.
   *
   * @private
   */
  _removeListeners() {
    this._ws.removeListener('message', this._onMessage);
    this._ws.removeListener('close', this._onWssClose);
    this._ws.removeListener('error', this._onWssError);
  }
}

module.exports = Multiplexer;
module.exports.createMultiplexer = function createMultiplexer(ws, options) {
  return new Multiplexer(ws, options);
};
module.exports.DEFAULT_INITIAL_WINDOW = DEFAULT_INITIAL_WINDOW;
module.exports.MAX_DATA_SIZE = MAX_DATA_SIZE;
