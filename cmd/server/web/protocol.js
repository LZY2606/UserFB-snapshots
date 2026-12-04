// Teaching-only one-way key chain used by the browser lab and test/checks.mjs.
// Not a messaging product; not Signal; no key agreement or bidirectional
// ratchet. See README.md for the full frame and nonce conventions.
//
//	messageKey = HMAC-SHA256(chainKey, UTF8("message"))
//	nextKey    = HMAC-SHA256(chainKey, UTF8("chain"))
//	AES-256-GCM, 12-byte all-zero nonce, AAD = channelID(8) || index(8, BE)
//	frame      = channelID(8) || index(8, BE) || ciphertext (GCM tag included)
//
// Bytes are Uint8Array. SHA-256/HMAC come from Web Crypto (crypto.subtle,
// available in both the browser and Node), so no cryptography is vendored.

export const MAX_SKIPPED = 8;
export const HEADER_SIZE = 16;
export const TAG_SIZE = 16;
export const NONCE_SIZE = 12;
export const MIN_FRAME_SIZE = HEADER_SIZE + TAG_SIZE;

export const ERR = Object.freeze({
  FRAME_TOO_SHORT: 'frame-too-short',
  CHANNEL_MISMATCH: 'channel-mismatch',
  INDEX_EXHAUSTED: 'index-exhausted',
  TOO_FAR_AHEAD: 'too-far-ahead',
  DUPLICATE: 'duplicate',
  AUTHENTICATION: 'authentication',
  PERSISTENCE: 'persistence',
  PAYLOAD_MISMATCH: 'payload-mismatch',
  EMPTY_LOGICAL_ID: 'empty-logical-id',
});

export class ProtocolError extends Error {
  constructor(code, message) {
    super(message || code);
    this.name = 'ProtocolError';
    this.code = code;
  }
}

const subtle = globalThis.crypto?.subtle;
if (!subtle) throw new Error('Web Crypto (crypto.subtle) is required');

const encoder = new TextEncoder();
const utf8Message = encoder.encode('message');
const utf8Chain = encoder.encode('chain');

function requireBytes(value, length, what) {
  if (!(value instanceof Uint8Array) || value.length !== length) {
    throw new TypeError(`${what} must be a Uint8Array of length ${length}`);
  }
}

async function importHmacKey(rawKey) {
  return subtle.importKey('raw', rawKey, {name: 'HMAC', hash: 'SHA-256'}, false, ['sign']);
}

async function hmacLabel(chainKey, label) {
  requireBytes(chainKey, 32, 'chain key');
  const key = await importHmacKey(chainKey);
  return new Uint8Array(await subtle.sign('HMAC', key, label));
}

/** HMAC-SHA256(chainKey, UTF8("message")) -> 32 bytes. */
export function messageKey(chainKey) {
  return hmacLabel(chainKey, utf8Message);
}

/** HMAC-SHA256(chainKey, UTF8("chain")) -> 32 bytes. */
export function nextChainKey(chainKey) {
  return hmacLabel(chainKey, utf8Chain);
}

/** AAD = channelID (8 bytes) || index (uint64 big endian). */
export function associatedData(channelID, index) {
  requireBytes(channelID, 8, 'channelID');
  if (!isUint64(index)) throw new TypeError('index must be a uint64');
  const aad = new Uint8Array(HEADER_SIZE);
  aad.set(channelID, 0);
  writeUint64BE(aad, 8, index);
  return aad;
}

/** frame = channelID(8) || index(8, BE) || ciphertext. */
export function makeFrame(channelID, index, ciphertext) {
  requireBytes(channelID, 8, 'channelID');
  if (!isUint64(index)) throw new TypeError('index must be a uint64');
  if (!(ciphertext instanceof Uint8Array)) throw new TypeError('ciphertext must be Uint8Array');
  const frame = new Uint8Array(HEADER_SIZE + ciphertext.length);
  frame.set(channelID, 0);
  writeUint64BE(frame, 8, index);
  frame.set(ciphertext, HEADER_SIZE);
  return frame;
}

/** Parse and validate the frame, returning [channelID, index, ciphertext]. */
export function parseFrame(frame) {
  if (!(frame instanceof Uint8Array)) throw new TypeError('frame must be Uint8Array');
  if (frame.length < MIN_FRAME_SIZE) {
    throw new ProtocolError(ERR.FRAME_TOO_SHORT,
      `frame is ${frame.length} bytes, need at least ${MIN_FRAME_SIZE}`);
  }
  const channelID = frame.slice(0, 8);
  const index = readUint64BE(frame, 8);
  const ciphertext = frame.slice(HEADER_SIZE);
  return {channelID, index, ciphertext};
}

export function readUint64BE(bytes, offset) {
  const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const hi = dv.getUint32(offset, false);
  const lo = dv.getUint32(offset + 4, false);
  const value = hi * 0x100000000 + lo;
  if (!Number.isSafeInteger(value)) {
    throw new ProtocolError(ERR.INDEX_EXHAUSTED, 'index exceeds the safe teaching range');
  }
  return value;
}

// This lab uses JS Numbers, so indexes are limited to MAX_SAFE_INTEGER. The
// teaching sequence never approaches that; the limit is documented, not hidden.
const UINT64_LIMIT = Number.MAX_SAFE_INTEGER;

export function isUint64(index) {
  return Number.isSafeInteger(index) && index >= 0 && index <= UINT64_LIMIT;
}

export function writeUint64BE(bytes, offset, index) {
  if (!isUint64(index)) throw new TypeError('index must be a safe non-negative integer');
  const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  dv.setUint32(offset, Math.floor(index / 0x100000000), false);
  dv.setUint32(offset + 4, index % 0x100000000, false);
}

async function aesKey(messageKey) {
  requireBytes(messageKey, 32, 'message key');
  return subtle.importKey('raw', messageKey, {name: 'AES-GCM', length: 256}, false, ['encrypt', 'decrypt']);
}

/** AES-256-GCM seal with a 12-byte all-zero nonce. */
export async function sealMessage(messageKeyBytes, channelID, index, plaintext) {
  if (!(plaintext instanceof Uint8Array)) throw new TypeError('plaintext must be Uint8Array');
  const key = await aesKey(messageKeyBytes);
  return new Uint8Array(await subtle.encrypt(
    {name: 'AES-GCM', iv: new Uint8Array(NONCE_SIZE), additionalData: associatedData(channelID, index), tagLength: 128},
    key,
    plaintext,
  ));
}

/** AES-256-GCM open; the 16-byte tag is checked and removed. */
export async function openMessage(messageKeyBytes, channelID, index, ciphertext) {
  const key = await aesKey(messageKeyBytes);
  try {
    const plaintext = await subtle.decrypt(
      {name: 'AES-GCM', iv: new Uint8Array(NONCE_SIZE), additionalData: associatedData(channelID, index), tagLength: 128},
      key,
      ciphertext,
    );
    return new Uint8Array(plaintext);
  } catch {
    throw new ProtocolError(ERR.AUTHENTICATION, `authentication failed for index ${index}`);
  }
}

export function hex(bytes) {
  let out = '';
  for (const byte of bytes) out += byte.toString(16).padStart(2, '0');
  return out;
}

export function fromHex(text) {
  const clean = String(text).trim().replace(/\s+/g, '');
  if (clean.length % 2 !== 0 || !/^[0-9a-fA-F]*$/.test(clean)) {
    throw new TypeError('expected an even-length hex string');
  }
  const out = new Uint8Array(clean.length / 2);
  for (let i = 0; i < out.length; i++) out[i] = parseInt(clean.slice(i * 2, i * 2 + 2), 16);
  return out;
}

export function textBytes(text) {
  return encoder.encode(String(text));
}

export function bytesText(bytes) {
  return new TextDecoder().decode(bytes);
}

async function sha256Hex(input) {
  const digest = await subtle.digest('SHA-256', input);
  return hex(new Uint8Array(digest));
}

function cloneState(state) {
  return {
    nextIndex: state.nextIndex,
    chainKey: state.chainKey.slice(),
    skipped: state.skipped.map((entry) => ({index: entry.index, key: entry.key.slice()})),
  };
}

/** Durable receive state. Store.save(candidate) must be atomic. */
export class Receiver {
  #channelID;
  #state;
  #store;

  constructor(channelID, rootKey, store) {
    requireBytes(channelID, 8, 'channelID');
    requireBytes(rootKey, 32, 'root key');
    if (!store || typeof store.save !== 'function') throw new TypeError('store.save is required');
    this.#channelID = channelID.slice();
    this.#state = {nextIndex: 0, chainKey: rootKey.slice(), skipped: []};
    this.#store = store;
  }

  /** Display-safe view: counters and a chain digest only. */
  async snapshot() {
    return {
      nextIndex: this.#state.nextIndex,
      skippedCount: this.#state.skipped.length,
      chainDigest: await sha256Hex(this.#state.chainKey),
    };
  }

  skippedIndexes() {
    return this.#state.skipped.map((entry) => entry.index);
  }

  /**
   * Authenticate one frame. Plaintext is returned only after authentication
   * and an atomic store.save of the candidate state both succeed.
   */
  async receive(frame) {
    const parsed = parseFrame(frame);
    if (!equalBytes(parsed.channelID, this.#channelID)) {
      throw new ProtocolError(ERR.CHANNEL_MISMATCH, 'frame channel does not match');
    }
    if (parsed.index >= this.#state.nextIndex) {
      return this.#receiveForward(parsed.index, parsed.ciphertext);
    }
    return this.#receiveSkipped(parsed.index, parsed.ciphertext);
  }

  async #commit(candidate) {
    try {
      await this.#store.save(cloneState(candidate));
    } catch (cause) {
      throw new ProtocolError(ERR.PERSISTENCE, `receive state persistence failed: ${cause?.message ?? cause}`);
    }
    this.#state = candidate;
  }

  async #receiveForward(index, ciphertext) {
    if (!Number.isSafeInteger(index + 1)) throw new ProtocolError(ERR.INDEX_EXHAUSTED, 'index space exhausted');
    const distance = index - this.#state.nextIndex;
    const remaining = MAX_SKIPPED - this.#state.skipped.length;
    // Reject before deriving anything: no unbounded loop, no eviction of keys
    // already cached for genuine messages.
    if (distance > remaining) {
      throw new ProtocolError(ERR.TOO_FAR_AHEAD,
        `index ${index} is ${distance} ahead of ${this.#state.nextIndex}; remaining skipped-key capacity is ${remaining}`);
    }

    const candidate = cloneState(this.#state);
    let cursor = this.#state.chainKey;
    for (let offset = 0; offset < distance; offset++) {
      const skippedKey = await messageKey(cursor);
      cursor = await nextChainKey(cursor);
      candidate.skipped.push({index: this.#state.nextIndex + offset, key: skippedKey});
    }
    const messageKeyBytes = await messageKey(cursor);
    const nextKey = await nextChainKey(cursor);
    candidate.chainKey = nextKey;
    candidate.nextIndex = index + 1;

    const plaintext = await openMessage(messageKeyBytes, this.#channelID, index, ciphertext);
    await this.#commit(candidate);
    return plaintext;
  }

  async #receiveSkipped(index, ciphertext) {
    const position = this.#state.skipped.findIndex((entry) => entry.index === index);
    if (position === -1) {
      throw new ProtocolError(ERR.DUPLICATE,
        `index ${index} is already consumed (next index ${this.#state.nextIndex})`);
    }
    const skippedKey = this.#state.skipped[position].key;
    // A forged tag for a cached index must not consume the cached key.
    const plaintext = await openMessage(skippedKey, this.#channelID, index, ciphertext);
    const candidate = cloneState(this.#state);
    candidate.skipped.splice(position, 1);
    await this.#commit(candidate);
    return plaintext;
  }
}

/** In-memory atomic store for demos and checks. */
export class MemoryStore {
  constructor() { this.data = null; this.saves = 0; }
  async save(state) { this.data = cloneState(state); this.saves += 1; }
}

/** Store that fails while `this.fail` is true, then succeeds. */
export class FlakyStore extends MemoryStore {
  constructor({fail = false} = {}) { super(); this.fail = fail; this.failed = 0; }
  async save(state) {
    if (this.fail) {
      this.failed += 1;
      throw new Error('simulated persistence failure');
    }
    return super.save(state);
  }
}

/**
 * Send chain. A logical message id owns the ciphertext saved on first send:
 * retrying with the same payload returns those exact bytes, and changing the
 * payload is refused rather than reusing the index.
 */
export class Sender {
  #channelID;
  #nextIndex = 0;
  #chainKey;
  #records = new Map();

  constructor(channelID, rootKey) {
    requireBytes(channelID, 8, 'channelID');
    requireBytes(rootKey, 32, 'root key');
    this.#channelID = channelID.slice();
    this.#chainKey = rootKey.slice();
  }

  async send(logicalID, plaintext) {
    if (typeof logicalID !== 'string' || logicalID.length === 0) {
      throw new ProtocolError(ERR.EMPTY_LOGICAL_ID, 'logical message id is required');
    }
    if (!(plaintext instanceof Uint8Array)) throw new TypeError('plaintext must be Uint8Array');
    const record = this.#records.get(logicalID);
    if (record) {
      if (!equalBytes(record.payload, plaintext)) {
        throw new ProtocolError(ERR.PAYLOAD_MISMATCH,
          `logical message ${JSON.stringify(logicalID)} already has different content`);
      }
      return record.frame.slice();
    }
    if (!Number.isSafeInteger(this.#nextIndex + 1)) {
      throw new ProtocolError(ERR.INDEX_EXHAUSTED, 'index space exhausted');
    }

    const messageKeyBytes = await messageKey(this.#chainKey);
    const nextKey = await nextChainKey(this.#chainKey);
    const index = this.#nextIndex;
    const ciphertext = await sealMessage(messageKeyBytes, this.#channelID, index, plaintext);
    const frame = makeFrame(this.#channelID, index, ciphertext);

    this.#chainKey = nextKey;
    this.#nextIndex = index + 1;
    this.#records.set(logicalID, {payload: plaintext.slice(), frame: frame.slice()});
    return frame.slice();
  }

  async snapshot() {
    return {nextIndex: this.#nextIndex, chainDigest: await sha256Hex(this.#chainKey)};
  }
}

function equalBytes(a, b) {
  if (a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
  return true;
}
