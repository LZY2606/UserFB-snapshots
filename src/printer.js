// 可暂停的本地打印机模拟器。
// 维护自己的“打印机纸面计数”（printedCount/printedJobs），与会话账本独立，
// 用于对照“哪一面真的打过”。支持：暂停、断连、丢失回执、暂扣回执（迟到回执）。

export class PrinterSimulator {
  constructor() {
    this.online = true;
    this.paused = false;
    this.loseAcks = false; // 打印了但回执丢失 -> 会话侧“已发未确认”
    this.holdAcks = false; // 回执暂扣，flushAcks 时才迟到送达
    this.printedCount = 0;
    this.printedJobs = [];
    this.heldJobs = []; // 暂停/离线期间收到、尚未打印的作业
    this.pendingAcks = []; // 暂扣的回执
    this.onAck = null;
    this.onLinkChange = null;
    this.onChange = null;
  }

  _changed() {
    if (this.onChange) this.onChange(this);
  }

  submit(job) {
    if (this.online && !this.paused) this._print(job);
    else {
      this.heldJobs.push({ ...job });
      this._changed();
    }
  }

  _print(job) {
    this.printedCount += 1;
    this.printedJobs.push({ ...job, at: new Date().toISOString() });
    if (this.loseAcks) {
      // 回执丢失：纸面其实打了，但会话永远收不到这张回执
    } else if (this.holdAcks) {
      this.pendingAcks.push({ ...job });
    } else if (this.onAck) {
      this.onAck({ ...job });
    }
    this._changed();
  }

  _drain() {
    if (this.online && !this.paused && this.heldJobs.length) {
      const jobs = this.heldJobs.splice(0);
      for (const j of jobs) this._print(j);
    }
  }

  pause() {
    this.paused = true;
    this._changed();
  }

  resume() {
    this.paused = false;
    this._drain();
    this._changed();
  }

  disconnect() {
    if (!this.online) return;
    this.online = false;
    if (this.onLinkChange) this.onLinkChange(false);
    this._changed();
  }

  reconnect() {
    if (this.online) return;
    this.online = true;
    if (this.onLinkChange) this.onLinkChange(true);
    this._drain();
    this._changed();
  }

  setLoseAcks(v) {
    this.loseAcks = !!v;
    this._changed();
  }

  setHoldAcks(v) {
    this.holdAcks = !!v;
    this._changed();
  }

  // 把暂扣的回执（可能已是旧尝试）迟到送出
  flushAcks() {
    const acks = this.pendingAcks.splice(0);
    for (const a of acks) if (this.onAck) this.onAck(a);
    this._changed();
    return acks.length;
  }

  // 手工注入一张回执（演示重复回执 / 迟到回执）
  emitAck(job) {
    if (this.onAck) this.onAck({ ...job });
  }

  state() {
    return {
      online: this.online,
      paused: this.paused,
      loseAcks: this.loseAcks,
      holdAcks: this.holdAcks,
      printedCount: this.printedCount,
      printedJobs: this.printedJobs,
      heldCount: this.heldJobs.length,
      pendingAcks: this.pendingAcks,
    };
  }

  toJSON() {
    return { printedCount: this.printedCount, printedJobs: this.printedJobs };
  }

  restore(d) {
    this.printedCount = d.printedCount || 0;
    this.printedJobs = d.printedJobs || [];
  }
}
