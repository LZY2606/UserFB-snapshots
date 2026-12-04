// UI-independent session used by the browser controller (app.js) and by
// headless checks. Every operation here corresponds to a control in index.html.
// It moves teaching bytes only; it is not a chat client and not Signal.
import {ERR, MAX_SKIPPED, ProtocolError, Receiver, Sender, bytesText, textBytes} from './protocol.js';

/** In-memory durable store with a UI-visible failure switch. */
export class LabStore {
  constructor() { this.fail = false; this.commit = null; this.saves = 0; this.failed = 0; }
  async save(candidate) {
    if (this.fail) {
      this.failed += 1;
      throw new Error('simulated persistence failure');
    }
    // Commit a deep copy; the live receiver state is replaced only after this
    // returns.
    this.commit = {
      nextIndex: candidate.nextIndex,
      chainKey: candidate.chainKey.slice(),
      skipped: candidate.skipped.map((entry) => ({index: entry.index, key: entry.key.slice()})),
    };
    this.saves += 1;
  }
}

export class LabSession {
  #channelID;
  #rootKey;
  store;
  sender;
  receiver;
  outgoing = [];
  lastPlaintext = '';
  note = {text: '', kind: 'info'};

  constructor(channelID, rootKey) {
    this.#channelID = channelID.slice();
    this.#rootKey = rootKey.slice();
    this.store = new LabStore();
    this.reset();
  }

  reset() {
    this.sender = new Sender(this.#channelID, this.#rootKey);
    this.receiver = new Receiver(this.#channelID, this.#rootKey, this.store);
    this.store.commit = null;
    this.store.saves = 0;
    this.store.failed = 0;
    this.store.fail = false;
    this.outgoing = [];
    this.lastPlaintext = '';
    this.note = {text: 'Chain reset to the public sample root key at index 0.', kind: 'info'};
  }

  /** Display-safe state; no key material and no unauthenticated content. */
  async snapshot() {
    const receive = await this.receiver.snapshot();
    const send = await this.sender.snapshot();
    return {
      ...receive,
      skippedIndexes: this.receiver.skippedIndexes(),
      senderNext: send.nextIndex,
      storeFail: this.store.fail,
      storeSaves: this.store.saves,
      plaintext: this.lastPlaintext,
      note: this.note,
      outgoing: this.outgoing
        .filter((entry) => entry.frame)
        .map((entry) => ({logicalID: entry.logicalID, text: entry.text, frame: entry.frame.slice()})),
      capacity: MAX_SKIPPED,
    };
  }

  /**
   * Send control. A retry of a known logical id returns the saved ciphertext
   * (and reports retried=true) without consuming an index.
   */
  async send(logicalID, text) {
    const known = this.outgoing.find((entry) => entry.logicalID === logicalID);
    const frame = await this.sender.send(logicalID, textBytes(text));
    if (known) {
      if (known.frame && frameIndexOf(known.frame) !== frameIndexOf(frame)) {
        throw new ProtocolError(ERR.PAYLOAD_MISMATCH, 'sender changed the index for a known id');
      }
      if (!known.frame) known.frame = frame.slice();
      this.note = {
        kind: 'ok',
        text: `逻辑消息 ${logicalID} 重试：返回已保存的原密文（序号 ${frameIndexOf(frame)}），未消费新序号。`,
      };
      return {frame: known.frame.slice(), retried: true};
    }
    this.outgoing.push({logicalID, text, frame: frame.slice()});
    this.note = {kind: 'ok', text: `逻辑消息 ${logicalID} 已发送为序号 ${frameIndexOf(frame)}。`};
    return {frame, retried: false};
  }

  /** "Same id, changed payload" control: must be refused. */
  async sendChanged(logicalID, text) {
    const known = this.outgoing.find((entry) => entry.logicalID === logicalID);
    if (known && known.text === text) {
      this.note = {
        kind: 'warn',
        text: `载荷未变化：同一 ID 的相同载荷重试会返回已保存的原密文。要观察“换载荷被拒绝”，请先修改载荷。`,
      };
      return {refused: false, unchanged: true};
    }
    try {
      await this.sender.send(logicalID, textBytes(text));
    } catch (err) {
      if (err instanceof ProtocolError && err.code === ERR.PAYLOAD_MISMATCH) {
        this.note = {
          kind: 'error',
          text: `已拒绝：${logicalID} 已绑定不同内容。原密文与原序号保持不变；新内容请换用新的逻辑 ID。`,
        };
      } else {
        this.note = {kind: 'error', text: String(err.message ?? err)};
      }
      throw err;
    }
    // Only reachable when the id was not yet known: this was a first send and
    // it already consumed an index, which callers must record.
    this.note = {
      kind: 'ok',
      text: `新逻辑消息 ${logicalID} 作为首次发送已生成密文；请记录它以便交付。`,
    };
    return {refused: false, unchanged: false};
  }

  /** Record frames produced outside send() (fixtures, demos, tests). */
  adopt(logicalID, text, frame) {
    if (!this.outgoing.some((entry) => entry.logicalID === logicalID)) {
      this.outgoing.push({logicalID, text, frame: frame.slice()});
    }
  }

  /**
   * Deliver a genuine saved frame by index, or the frame with the lowest index
   * when index is empty. The "lowest" rule keeps the control predictable after
   * out-of-order deliveries; saved frames are never removed, so duplicates and
   * persistence retries reuse the very same ciphertext.
   */
  async deliver(index) {
    const entry = this.#frameEntry(index);
    if (!entry) {
      this.note = {kind: 'warn', text: '本次会话没有可交付的真实帧。'};
      return {ok: false, code: 'no-frame'};
    }
    return this.#deliverFrame(entry.frame, `交付序号 ${frameIndexOf(entry.frame)}`);
  }

  /** Tamper the final GCM tag byte of a saved frame and deliver it. */
  async deliverTampered(index) {
    const entry = this.#frameEntry(index);
    if (!entry) {
      this.note = {kind: 'warn', text: `本次会话没有序号 ${index} 的真实帧可供篡改。`};
      return {ok: false, code: 'no-frame'};
    }
    const tampered = entry.frame.slice();
    tampered[tampered.length - 1] ^= 0xff;
    return this.#deliverFrame(tampered, `篡改标签后交付序号 ${frameIndexOf(entry.frame)}`);
  }

  /** Saved frame with the given index, or the lowest-index frame when empty. */
  #frameEntry(index) {
    const framed = this.outgoing.filter((candidate) => candidate.frame);
    if (index === null || index === undefined) {
      return framed.reduce((lowest, candidate) => (
        !lowest || frameIndexOf(candidate.frame) < frameIndexOf(lowest.frame) ? candidate : lowest
      ), null);
    }
    return framed.find((candidate) => frameIndexOf(candidate.frame) === index) ?? null;
  }

  toggleStore() {
    this.store.fail = !this.store.fail;
    this.note = this.store.fail
      ? {kind: 'warn', text: '已开启持久化失败：下一次认证成功也不会提交状态或发布明文。'}
      : {kind: 'ok', text: '持久化已恢复：用同一密文重新交付即可完成接收。'};
    return this.store.fail;
  }

  async #deliverFrame(frame, label) {
    try {
      const plaintext = await this.receiver.receive(frame);
      this.lastPlaintext = bytesText(plaintext);
      this.note = {kind: 'ok', text: `${label}：认证成功，已提交接收状态并发布明文。`};
      return {ok: true, plaintext: this.lastPlaintext};
    } catch (err) {
      // Clear the released plaintext on any failure: unauthenticated content
      // must never remain on screen as a preview.
      this.lastPlaintext = '';
      const duplicate = err instanceof ProtocolError && err.code === ERR.DUPLICATE;
      this.note = {kind: duplicate ? 'warn' : 'error', text: `${label}：${explain(err)}`};
      return {ok: false, code: err?.code ?? 'error'};
    }
  }
}

export function explain(err) {
  if (!(err instanceof ProtocolError)) return String(err?.message ?? err);
  switch (err.code) {
    case ERR.AUTHENTICATION: return '认证失败（伪造标签或密钥不符）。链未推进、未缓存、未发布明文。';
    case ERR.DUPLICATE: return '重复消息：该序号已被消费。';
    case ERR.TOO_FAR_AHEAD: return `有界拒绝（bounded rejection）：${err.message}。未做任何派生，已缓存的合法密钥保持不变。`;
    case ERR.PERSISTENCE: return `持久化失败：${err.message}。本次接收未提交，状态未推进；用同一密文重试可成功。`;
    case ERR.CHANNEL_MISMATCH: return '帧不属于本通道。';
    case ERR.FRAME_TOO_SHORT: return `帧格式错误：${err.message}。`;
    case ERR.PAYLOAD_MISMATCH: return '该逻辑消息已绑定不同内容；原密文与原序号保持不变。';
    case ERR.EMPTY_LOGICAL_ID: return '逻辑消息 ID 不能为空。';
    default: return `${err.code}: ${err.message}`;
  }
}

export function frameIndexOf(frame) {
  return Number(new DataView(frame.buffer, frame.byteOffset, frame.byteLength).getBigUint64(8, false));
}