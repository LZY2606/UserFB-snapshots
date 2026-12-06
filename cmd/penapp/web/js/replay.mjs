// Deterministic sample-by-sample replay used by the settings page and by the
// bundled no-hardware script. Every input sample is mapped independently;
// there is deliberately no smoothing, filtering or image processing.

import { ContactMachine } from './contact.mjs';
import { mapValue } from './curve.mjs';

// replay takes a published config snapshot and an array of raw pressure
// samples and returns one frozen row per sample:
// {t, raw, mapped, contact, version}.
export function replay(configSnapshot, rawSamples) {
  const machine = new ContactMachine(configSnapshot.press, configSnapshot.release);
  return rawSamples.map((raw, i) => Object.freeze({
    t: i,
    raw,
    mapped: mapValue(configSnapshot.curve, raw),
    contact: machine.update(raw),
    version: configSnapshot.version,
  }));
}
