// Durable session storage.  Only the standard library is used: one JSON
// document per kind, written atomically through a temp file and rename.

import fs from 'node:fs';
import path from 'node:path';

export class Store {
  constructor(dir) {
    this.dir = dir;
    this.sessionsFile = path.join(dir, 'sessions.json');
    this.printersFile = path.join(dir, 'printers.json');
    this.enabled = true;
  }

  _read(file) {
    try {
      return JSON.parse(fs.readFileSync(file, 'utf8'));
    } catch (error) {
      if (error.code === 'ENOENT') return null;
      throw error;
    }
  }

  _writeAtomic(file, data) {
    if (!this.enabled) return;
    fs.mkdirSync(this.dir, {recursive: true});
    const tmp = `${file}.${process.pid}.tmp`;
    fs.writeFileSync(tmp, JSON.stringify(data, null, 2));
    fs.renameSync(tmp, file);
  }

  loadSessions() {
    const doc = this._read(this.sessionsFile);
    return doc && Array.isArray(doc.sessions) ? doc.sessions : [];
  }

  loadPrinters() {
    const doc = this._read(this.printersFile);
    return doc && Array.isArray(doc.printers) ? doc.printers : [];
  }

  saveSessions(sessions) {
    this._writeAtomic(this.sessionsFile, {
      schema: 1,
      savedAt: new Date().toISOString(),
      sessions: sessions.map((session) => session.getState()),
    });
  }

  savePrinters(printers) {
    this._writeAtomic(this.printersFile, {
      schema: 1,
      savedAt: new Date().toISOString(),
      printers: printers.map((printer) => printer.getState()),
    });
  }
}
