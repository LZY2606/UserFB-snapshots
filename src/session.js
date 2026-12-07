// 打印会话核心：手动双面、逐面确认、断连不确定、回执绑定尝试。
// 纯状态机，不依赖 I/O；发送通过注入的 transport 完成，便于测试与服务器复用。

export const sideKey = (sheet, side) => `${sheet}/${side}`;

export class PrintSession {
  constructor({ id, sheets }) {
    if (!Array.isArray(sheets) || sheets.length === 0) throw new Error('sheets 不能为空');
    this.id = id;
    this.sheets = sheets.map(String);
    this.phase = 'created'; // created -> fronts -> await-flip -> backs -> done | cancelled
    this.linkOnline = true;
    this.sides = {};
    for (const sheet of this.sheets) {
      for (const side of ['front', 'back']) {
        this.sides[sideKey(sheet, side)] = { sheet, side, status: 'pending', attempts: 0 };
      }
    }
    this.current = null; // 在途纸面 key（单面在途，确认后才送下一面）
    this.seq = 0;
    this.ledger = []; // 发送与确认分开记账
    this.transport = null; // (job:{sessionId,sheet,side,attempt}) => void
    this.onChange = null;
  }

  _log(type, info = {}) {
    this.ledger.push({ seq: ++this.seq, type, at: new Date().toISOString(), ...info });
  }

  _changed() {
    if (this.onChange) this.onChange(this);
  }

  // 正面按纸张顺序，背面按纸张反序
  order() {
    const fronts = this.sheets.map((s) => sideKey(s, 'front'));
    const backs = [...this.sheets].reverse().map((s) => sideKey(s, 'back'));
    return [...fronts, ...backs];
  }

  hasUncertain() {
    return Object.values(this.sides).some((s) => s.status === 'uncertain');
  }

  start() {
    if (this.phase !== 'created') throw new Error(`当前阶段 ${this.phase} 不能开始`);
    this.phase = 'fronts';
    this._log('started', { sheets: this.sheets.join(',') });
    this._pump();
  }

  _pump() {
    if (this.phase !== 'fronts' && this.phase !== 'backs') return;
    if (!this.linkOnline || this.current || this.hasUncertain()) return;
    const sideName = this.phase === 'fronts' ? 'front' : 'back';
    const nextKey = this.order().find(
      (k) => this.sides[k].side === sideName && this.sides[k].status === 'pending'
    );
    if (!nextKey) {
      this.phase = this.phase === 'fronts' ? 'await-flip' : 'done';
      this._log(this.phase === 'await-flip' ? 'await-flip' : 'done');
      this._changed();
      return;
    }
    const s = this.sides[nextKey];
    s.attempts += 1;
    s.status = 'sent';
    this.current = nextKey;
    this._log('sent', { sheet: s.sheet, side: s.side, attempt: s.attempts });
    if (this.transport) {
      this.transport({ sessionId: this.id, sheet: s.sheet, side: s.side, attempt: s.attempts });
    }
    this._changed();
  }

  // 操作者确认已人工翻纸，之后才允许送背面
  flip() {
    if (this.phase !== 'await-flip') throw new Error(`当前阶段 ${this.phase} 不能翻纸`);
    this._log('flipped', { note: '操作者确认人工翻纸' });
    this.phase = 'backs';
    this._pump();
  }

  // 断连或重印解决后继续发送（不会跳过不确定面）
  continue() {
    this._pump();
    this._changed();
  }

  // 断连：已发出但未确认的纸面标为不确定
  handleDisconnect() {
    if (!this.linkOnline) return;
    this.linkOnline = false;
    if (this.phase !== 'done' && this.phase !== 'cancelled') this._log('disconnected');
    if (this.current) {
      const s = this.sides[this.current];
      if (s.status === 'sent') {
        s.status = 'uncertain';
        this._log('uncertain', { sheet: s.sheet, side: s.side, attempt: s.attempts });
      }
      this.current = null;
    }
    this._changed();
  }

  // 重连：不自动重发、不算成功，必须等用户逐个裁定
  handleReconnect() {
    if (this.linkOnline) return;
    this.linkOnline = true;
    if (this.phase !== 'done' && this.phase !== 'cancelled') {
      this._log('reconnected', { note: '不自动重发，等待用户裁定不确定面' });
    }
    this._changed();
  }

  // 用户对不确定面做裁定：printed=已打印 / reprint=需要重印
  resolveUncertain(sheet, side, decision) {
    const s = this.sides[sideKey(sheet, side)];
    if (!s || s.status !== 'uncertain') throw new Error(`${sheet}/${side} 不是不确定状态`);
    if (decision === 'printed') {
      s.status = 'confirmed';
      this._log('resolved-printed', { sheet, side, attempt: s.attempts });
    } else if (decision === 'reprint') {
      s.status = 'pending';
      this._log('reprint-requested', { sheet, side, attempt: s.attempts + 1 });
    } else {
      throw new Error(`未知裁定: ${decision}`);
    }
    this._pump();
    this._changed();
  }

  // 回执绑定会话、纸面、发送尝试；旧尝试迟到或重复确认都不能推进队列
  receiveAck(ack) {
    const info = { sheet: ack.sheet, side: ack.side, attempt: ack.attempt };
    if (ack.sessionId && ack.sessionId !== this.id) {
      this._log('ack-ignored', { ...info, reason: 'wrong-session' });
      this._changed();
      return false;
    }
    const k = sideKey(ack.sheet, ack.side);
    const s = this.sides[k];
    if (!s) {
      this._log('ack-ignored', { ...info, reason: 'unknown-side' });
      this._changed();
      return false;
    }
    if (this.current === k && s.status === 'sent' && s.attempts === ack.attempt) {
      s.status = 'confirmed';
      this.current = null;
      this._log('acked', info);
      this._pump();
      this._changed();
      return true;
    }
    const reason =
      s.status === 'confirmed' ? 'duplicate' : s.status === 'sent' ? 'stale-attempt' : 'not-awaiting';
    this._log('ack-ignored', { ...info, reason });
    this._changed();
    return false;
  }

  // 取消只丢弃未发送面；已确认与不确定记录留存
  cancel() {
    if (this.phase === 'done' || this.phase === 'cancelled') return;
    for (const s of Object.values(this.sides)) {
      if (s.status === 'pending') s.status = 'discarded';
      else if (s.status === 'sent') {
        s.status = 'uncertain';
        this._log('uncertain', { sheet: s.sheet, side: s.side, attempt: s.attempts });
      }
    }
    this.current = null;
    this.phase = 'cancelled';
    this._log('cancelled', { note: '仅丢弃未发送面，已确认/不确定记录留存' });
    this._changed();
  }

  counts() {
    const c = { pending: 0, sent: 0, confirmed: 0, uncertain: 0, discarded: 0 };
    for (const s of Object.values(this.sides)) c[s.status] += 1;
    return c;
  }

  toJSON() {
    return {
      id: this.id,
      sheets: this.sheets,
      phase: this.phase,
      linkOnline: this.linkOnline,
      sides: this.sides,
      current: this.current,
      seq: this.seq,
      ledger: this.ledger,
    };
  }

  static fromJSON(d) {
    const s = new PrintSession({ id: d.id, sheets: d.sheets });
    s.phase = d.phase;
    s.linkOnline = d.linkOnline;
    s.sides = d.sides;
    s.current = d.current;
    s.seq = d.seq;
    s.ledger = d.ledger;
    return s;
  }
}
