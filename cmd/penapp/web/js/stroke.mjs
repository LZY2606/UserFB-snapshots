// Stroke lifecycle and completed-stroke history.
//
// The central rule: a stroke freezes its curve + threshold *version* at
// pointer-down. Saving a new settings version only affects the next stroke,
// and switching the active device never swaps the curve under a stroke that
// is still in flight. A pressure drop below release inside a stroke only
// flips the contact state; it never changes the frozen configuration.

import { ContactMachine } from './contact.mjs';
import { mapValue } from './curve.mjs';

// A Stroke is constructed exactly once, on pointer-down, from the config
// version that is published at that moment.
export class Stroke {
  constructor(configSnapshot, pointerId) {
    if (!configSnapshot || !Number.isInteger(configSnapshot.version)) {
      throw new Error('stroke requires a published config snapshot with an integer version');
    }
    this.pointerId = pointerId;
    this.deviceId = configSnapshot.deviceId;
    // Deep-freeze the snapshot so later saves or device switches cannot
    // mutate the curve this stroke is mapping against.
    this.config = Object.freeze({
      deviceId: configSnapshot.deviceId,
      version: configSnapshot.version,
      curve: Object.freeze(configSnapshot.curve.map((p) => Object.freeze({ ...p }))),
      press: configSnapshot.press,
      release: configSnapshot.release,
    });
    this.machine = new ContactMachine(this.config.press, this.config.release);
    this.samples = [];
    this.ended = false;
    this.canceled = false;
  }

  // Feed one raw pressure sample. Returns the per-sample row that the UI
  // shows: raw pressure, mapped pressure, contact state and config version.
  // No smoothing or filtering is applied to either value.
  addSample(raw, t = this.samples.length) {
    if (this.ended) throw new Error('cannot add samples to an ended stroke');
    const contact = this.machine.update(raw);
    const row = Object.freeze({
      t,
      raw,
      mapped: mapValue(this.config.curve, raw),
      contact,
      deviceId: this.deviceId,
      version: this.config.version,
    });
    this.samples.push(row);
    return row;
  }

  finish(reason) {
    if (this.ended) return this;
    this.ended = true;
    this.canceled = reason === 'cancel';
    return this;
  }
}

// CompletedStrokeHistory only keeps strokes that ended with pointer-up.
// Canceled strokes are deliberately excluded.
export class CompletedStrokeHistory {
  constructor() {
    this.strokes = [];
  }

  add(stroke) {
    if (!stroke.ended) throw new Error('only finished strokes enter history');
    if (stroke.canceled) return this.strokes.length;
    this.strokes.push(stroke);
    return this.strokes.length;
  }

  get length() {
    return this.strokes.length;
  }

  list() {
    return [...this.strokes];
  }
}

// StrokeManager tracks active strokes by pointerId independently of the
// currently selected device, so changing device mid-stroke cannot rebind an
// old stroke to another device's curve.
export class StrokeManager {
  constructor(history = new CompletedStrokeHistory()) {
    this.active = new Map();
    this.history = history;
  }

  begin(pointerId, configSnapshot) {
    if (this.active.has(pointerId)) throw new Error(`pointer ${pointerId} already has an active stroke`);
    const stroke = new Stroke(configSnapshot, pointerId);
    this.active.set(pointerId, stroke);
    return stroke;
  }

  sample(pointerId, raw, t) {
    const stroke = this.active.get(pointerId);
    if (!stroke) throw new Error(`no active stroke for pointer ${pointerId}`);
    return stroke.addSample(raw, t);
  }

  end(pointerId, reason) {
    const stroke = this.active.get(pointerId);
    if (!stroke) throw new Error(`no active stroke for pointer ${pointerId}`);
    stroke.finish(reason);
    this.active.delete(pointerId);
    this.history.add(stroke);
    return stroke;
  }

  hasActive() {
    return this.active.size > 0;
  }
}
