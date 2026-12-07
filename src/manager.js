// 会话管理：把会话状态机与打印机模拟器接线，并负责持久化。
// 会话账本与打印机计数都写入 data/sessions.json，重开页面可继续原会话。

import fs from 'node:fs';
import { PrintSession } from './session.js';

export class SessionManager {
  constructor({ printer, filePath = null }) {
    this.printer = printer;
    this.filePath = filePath;
    this.sessions = new Map();
    this.counter = 0;
    printer.onAck = (ack) => this._routeAck(ack);
    printer.onLinkChange = (online) => this._linkChanged(online);
    printer.onChange = () => this._save();
    if (filePath && fs.existsSync(filePath)) this._load();
  }

  _wire(s) {
    s.transport = (job) => this.printer.submit(job);
    s.onChange = () => this._save();
  }

  create(sheets) {
    const id = `sess-${Date.now().toString(36)}-${++this.counter}`;
    const s = new PrintSession({ id, sheets });
    this.sessions.set(id, s);
    this._wire(s);
    this._save();
    return s;
  }

  get(id) {
    return this.sessions.get(id);
  }

  list() {
    return [...this.sessions.values()].map((s) => ({
      id: s.id,
      phase: s.phase,
      sheets: s.sheets,
      counts: s.counts(),
    }));
  }

  _routeAck(ack) {
    const s = this.sessions.get(ack.sessionId);
    if (s) s.receiveAck(ack);
    this._save();
  }

  _linkChanged(online) {
    for (const s of this.sessions.values()) {
      if (online) s.handleReconnect();
      else s.handleDisconnect();
    }
    this._save();
  }

  _save() {
    if (!this.filePath) return;
    const data = {
      counter: this.counter,
      sessions: [...this.sessions.values()].map((s) => s.toJSON()),
      printer: this.printer.toJSON(),
    };
    fs.writeFileSync(this.filePath, JSON.stringify(data, null, 2));
  }

  _load() {
    const d = JSON.parse(fs.readFileSync(this.filePath, 'utf8'));
    this.counter = d.counter || 0;
    for (const sj of d.sessions || []) {
      const s = PrintSession.fromJSON(sj);
      this.sessions.set(s.id, s);
      this._wire(s);
    }
    if (d.printer) this.printer.restore(d.printer);
  }
}
