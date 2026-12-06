// Contact (touch) state machine with split press/release thresholds.
//
// The comparison always uses the RAW pressure; curve mapping never feeds it.
// Initial state is false. A raw value >= press turns contact on; while
// contacted only a raw value <= release turns it off again; values inside the
// dead band keep the previous state so pressure chatter at one boundary
// cannot flip the state back and forth.

import { isUnit } from './curve.mjs';

export function validateThresholds(press, release) {
  const errors = [];
  if (!isUnit(press)) errors.push('press 阈值必须在 0 到 1 之间');
  if (!isUnit(release)) errors.push('release 阈值必须在 0 到 1 之间');
  if (isUnit(press) && isUnit(release) && !(press > release)) {
    errors.push('press 必须严格大于 release（迟滞区间不能为空）');
  }
  return { ok: errors.length === 0, errors };
}

export class ContactMachine {
  constructor(press, release) {
    const check = validateThresholds(press, release);
    if (!check.ok) throw new Error(check.errors.join('；'));
    this.press = press;
    this.release = release;
    this.contact = false;
  }

  get state() {
    return this.contact;
  }

  update(raw) {
    if (!this.contact && raw >= this.press) this.contact = true;
    else if (this.contact && raw <= this.release) this.contact = false;
    return this.contact;
  }
}
