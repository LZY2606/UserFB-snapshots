// quantity-core.mjs
//
// Framework- and DOM-free core for the reusable quantity input component.
// Mirrors the Java service (com.quantlab.quantity): exact integer numerator/denominator
// millimetre values, the same draft/complete/invalid grammar, and round-half-away-from-zero
// formatting. Only the JavaScript standard library (BigInt) is used — no numeric packages.
//
// The three layers the UI must keep visibly separate are represented here too:
//   1. input text   -> QuantityField.text        (the editable string, never reformatted while typing)
//   2. unit         -> QuantityField.unit        ('mm' | 'cm' | 'inch'; 1 inch = 25.4 mm = 127/5)
//   3. standard value -> QuantityField.committedMm (exact Rational in millimetres)

export const UNIT_CODES = ['mm', 'cm', 'inch'];

export const UNIT_META = {
  mm: { code: 'mm', label: '毫米', factor: () => Rational.of(1n, 1n) },
  cm: { code: 'cm', label: '厘米', factor: () => Rational.of(10n, 1n) },
  inch: { code: 'inch', label: '英寸', factor: () => Rational.of(127n, 5n) }, // 25.4 mm exactly
};

export const MIN_EXPONENT = -18;
export const MAX_EXPONENT = 18;
export const MAX_SIGNIFICANT_DIGITS = 30;
export const DEFAULT_DECIMALS = 4;

export const CODE = {
  EMPTY: 'EMPTY',
  SIGN_ONLY: 'SIGN_ONLY',
  TRAILING_DOT: 'TRAILING_DOT',
  LEADING_DOT_NO_DIGIT: 'LEADING_DOT_NO_DIGIT',
  EXPONENT_INCOMPLETE: 'EXPONENT_INCOMPLETE',
  SYNTAX: 'SYNTAX',
  EXPONENT_RANGE: 'EXPONENT_RANGE',
  SIGNIFICANT_DIGITS: 'SIGNIFICANT_DIGITS_LIMIT',
  OK: 'OK',
  UNIT_SWITCH_BLOCKED: 'UNIT_SWITCH_BLOCKED',
};

function gcdBigInt(a, b) {
  a = a < 0n ? -a : a;
  b = b < 0n ? -b : b;
  while (b !== 0n) {
    const t = a % b;
    a = b;
    b = t;
  }
  return a;
}

/** Exact signed rational; denominator positive and reduced by gcd. */
export class Rational {
  constructor(num, den = 1n) {
    num = typeof num === 'bigint' ? num : BigInt(num);
    den = typeof den === 'bigint' ? den : BigInt(den);
    if (den === 0n) throw new Error('Rational: zero denominator');
    if (den < 0n) {
      num = -num;
      den = -den;
    }
    const g = gcdBigInt(num, den);
    if (g > 1n) {
      num = num / g;
      den = den / g;
    }
    this.num = num;
    this.den = den;
  }

  static of(num, den = 1n) {
    return new Rational(num, den);
  }

  static zero() {
    return Rational.of(0n, 1n);
  }

  isZero() {
    return this.num === 0n;
  }

  signum() {
    return this.num > 0n ? 1 : this.num < 0n ? -1 : 0;
  }

  mul(other) {
    return new Rational(this.num * other.num, this.den * other.den);
  }

  div(other) {
    if (other.isZero()) throw new Error('Rational.div: division by zero');
    return new Rational(this.num * other.den, this.den * other.num);
  }

  add(other) {
    return new Rational(
      this.num * other.den + other.num * this.den,
      this.den * other.den,
    );
  }

  neg() {
    return new Rational(-this.num, this.den);
  }

  /** -1 / 0 / 1 comparison. */
  cmp(other) {
    const a = this.num * other.den;
    const b = other.num * this.den;
    return a < b ? -1 : a > b ? 1 : 0;
  }

  equals(other) {
    return other instanceof Rational && this.num === other.num && this.den === other.den;
  }

  /** Round to scale fractional digits, half away from zero; returns the scaled BigInt k. */
  roundScaled(scale) {
    if (scale < 0) throw new Error('scale must be >= 0');
    const power = 10n ** BigInt(scale);
    const absNum = this.num < 0n ? -this.num : this.num;
    const scaled = absNum * power;
    const quotient = scaled / this.den;
    const remainder = scaled % this.den;
    let k = quotient;
    if (remainder * 2n >= this.den) k += 1n; // tie or above -> round away from zero
    return this.num < 0n ? -k : k;
  }

  /** Fixed-point string with exactly `scale` digits after the dot (rounded half away). */
  toFixed(scale) {
    const k = this.roundScaled(scale);
    const negative = k < 0n;
    const digits = (negative ? -k : k).toString();
    let out = '';
    if (negative) out += '-';
    if (scale === 0) return out + digits;
    if (digits.length <= scale) {
      out += '0.' + '0'.repeat(scale - digits.length) + digits;
    } else {
      out += digits.slice(0, digits.length - scale) + '.' + digits.slice(digits.length - scale);
    }
    return out;
  }

  /** Rounded to at most `scale` decimals, trailing zeros stripped (display form). */
  toTrimmedFixed(scale) {
    let fixed = this.toFixed(scale);
    if (!fixed.includes('.')) return fixed;
    fixed = fixed.replace(/0+$/, '').replace(/\.$/, '');
    return fixed;
  }

  toFractionString() {
    return this.den === 1n ? this.num.toString() : `${this.num}/${this.den}`;
  }

  /** Approximate decimal with `scale` digits after the point (rounded). */
  toApproxDecimal(scale = 6) {
    return this.toFixed(scale);
  }

  toJSON() {
    return { num: this.num.toString(), den: this.den.toString() };
  }

  toString() {
    return this.toFractionString();
  }
}

export function unitFactor(unitCode) {
  const meta = UNIT_META[unitCode];
  if (!meta) throw new Error(`unknown unit: ${unitCode}`);
  return meta.factor();
}

/** Convert an exact value expressed in `fromUnit` to millimetres. */
export function toMillimetres(valueInUnit, fromUnit) {
  return valueInUnit.mul(unitFactor(fromUnit));
}

/** Convert an exact millimetre rational to a value expressed in `unit`. */
export function fromMillimetres(mm, unit) {
  return mm.div(unitFactor(unit));
}

/** Format an exact millimetre value in the given unit, rounded half-away at `decimals`. */
export function formatMmInUnit(mm, unit, decimals, { fixed = false } = {}) {
  const valueInUnit = fromMillimetres(mm, unit);
  return fixed ? valueInUnit.toFixed(decimals) : valueInUnit.toTrimmedFixed(decimals);
}

function isDigit(ch) {
  return ch >= '0' && ch <= '9';
}

function countSignificantDigits(digits) {
  let first = 0;
  while (first < digits.length && digits[first] === '0') first++;
  if (first === digits.length) return 1; // zero
  return digits.length - first;
}

function draft(code, message) {
  return { kind: 'draft', code, message, value: null, significantDigits: 0, exponent: null };
}

function invalid(code, message) {
  return { kind: 'invalid', code, message, value: null, significantDigits: 0, exponent: null };
}

/**
 * Classify raw text exactly like the Java QuantitySyntax parser.
 * Returns {kind:'draft'|'complete'|'invalid', code, message, value?:Rational (literal in its
 * own unit), significantDigits, exponent}.
 */
export function classifyInput(raw) {
  const text = raw == null ? '' : String(raw);
  const len = text.length;
  if (len === 0) {
    return draft(CODE.EMPTY, '输入为空：请输入长度数值（支持小数与科学记数法，如 25.4、1e-3）');
  }

  let i = 0;
  let negative = false;
  const first = text[0];
  if (first === '-' || first === '+') {
    negative = first === '-';
    i++;
    if (i === len) {
      return draft(CODE.SIGN_ONLY,
        negative ? '只有负号“-”，还不是完整数字，请继续输入数字'
                 : '只有正号“+”，还不是完整数字，请继续输入数字');
    }
  }

  let mantissaDigits = '';
  let hasMantissaDigit = false;
  let digitsBeforeDot = 0;
  while (i < len && isDigit(text[i])) {
    mantissaDigits += text[i];
    hasMantissaDigit = true;
    digitsBeforeDot++;
    i++;
  }

  let digitsAfterDot = 0;
  if (i < len && text[i] === '.') {
    i++; // consume dot
    const startAfterDot = i;
    while (i < len && isDigit(text[i])) {
      mantissaDigits += text[i];
      hasMantissaDigit = true;
      digitsAfterDot++;
      i++;
    }
    if (digitsAfterDot === 0) {
      if (i === len) {
        if (!hasMantissaDigit) {
          return draft(CODE.LEADING_DOT_NO_DIGIT, '只有小数点“.”，请继续输入小数数字');
        }
        return draft(CODE.TRAILING_DOT,
          '末尾的小数点“.”尚未完成，请继续输入小数位或指数（如 1.2、1.e3）');
      }
      const afterDot = text[i];
      if (afterDot !== 'e' && afterDot !== 'E') {
        return invalid(CODE.SYNTAX, `小数点后需要数字，但遇到了“${afterDot}”`);
      }
      // "1.e2" is valid; "1.e" falls through to the exponent draft.
    }
  }

  let exponent = null;
  if (i < len && (text[i] === 'e' || text[i] === 'E')) {
    const exponentStart = i;
    i++; // consume e/E
    let exponentNegative = false;
    if (i < len && (text[i] === '+' || text[i] === '-')) {
      exponentNegative = text[i] === '-';
      i++;
    }
    const exponentDigitsStart = i;
    while (i < len && isDigit(text[i])) i++;
    const exponentDigitCount = i - exponentDigitsStart;
    if (exponentDigitCount === 0) {
      const fragment = text.slice(exponentStart);
      if (i === len) {
        return draft(CODE.EXPONENT_INCOMPLETE,
          `科学计数法的指数尚未写完（当前片段“${fragment}”），请继续输入指数数字，例如 1e-3`);
      }
      return invalid(CODE.SYNTAX, `科学计数法指数格式错误：“${fragment}”中指数符号后需要数字`);
    }
    if (i !== len) {
      return invalid(CODE.SYNTAX, `科学计数法指数之后存在多余字符“${text[i]}”`);
    }
    const exponentDigits = text.slice(exponentDigitsStart, i);
    let exponentValue = BigInt(exponentDigits);
    if (exponentNegative) exponentValue = -exponentValue;
    if (exponentValue < BigInt(MIN_EXPONENT) || exponentValue > BigInt(MAX_EXPONENT)) {
      return invalid(CODE.EXPONENT_RANGE,
        `科学计数法指数必须在 ${MIN_EXPONENT} 到 ${MAX_EXPONENT} 之间，当前为 ${exponentValue.toString()}`);
    }
    exponent = Number(exponentValue);
  } else if (i !== len) {
    const bad = text[i];
    if (bad === '.') {
      return invalid(CODE.SYNTAX, '数字中出现了多个小数点');
    }
    return invalid(CODE.SYNTAX, `无法识别的字符“${bad}”（仅允许数字、小数点、e/E 与正负号）`);
  }

  if (!hasMantissaDigit) {
    return invalid(CODE.SYNTAX, '数字缺少整数或小数位');
  }

  const significantDigits = countSignificantDigits(mantissaDigits);
  if (significantDigits > MAX_SIGNIFICANT_DIGITS) {
    return invalid(CODE.SIGNIFICANT_DIGITS,
      `十进制有效数字最多 ${MAX_SIGNIFICANT_DIGITS} 位，当前约 ${significantDigits} 位`);
  }

  const fractionalDigits = mantissaDigits.length - digitsBeforeDot;
  const power = (exponent === null ? 0 : exponent) - fractionalDigits;
  const mantissaInteger = BigInt(mantissaDigits);
  let value;
  if (mantissaInteger === 0n) {
    value = Rational.zero();
  } else if (power >= 0) {
    value = Rational.of(mantissaInteger * 10n ** BigInt(power), 1n);
  } else {
    value = Rational.of(mantissaInteger, 10n ** BigInt(-power));
  }
  if (negative) value = value.neg();
  return {
    kind: 'complete',
    code: CODE.OK,
    message: `完整数字，可解析为精确有理数 ${value.toFractionString()}`,
    value,
    significantDigits,
    exponent,
  };
}

/**
 * DOM-free quantity state machine. The DOM component (quantity-input.js) forwards raw input
 * events and calls the same transitions; checks.mjs drives this class directly.
 */
export class QuantityField {
  constructor(options = {}) {
    this._listeners = new Map();
    this.units = Array.isArray(options.units) && options.units.length ? options.units : UNIT_CODES.slice();
    this.unit = this.units.includes(options.unit) ? options.unit : (this.units[0] || 'mm');
    this.decimals = Number.isInteger(options.decimals)
      ? Math.max(0, Math.min(12, options.decimals))
      : DEFAULT_DECIMALS;
    this.maxTextLength = Number.isInteger(options.maxTextLength) ? options.maxTextLength : null;

    this.text = options.initialText ?? '';
    /** Exact committed standard value in millimetres (Rational) or null. */
    this.committedMm = options.initialMm
      ? Rational.of(options.initialMm.num, options.initialMm.den ?? 1n)
      : null;
    /** dirty = the editor text is a user edit not yet folded into the committed value. */
    this.dirty = this.committedMm === null ? this.text.length > 0 : false;

    this.parse = classifyInput(this.text);
    /** Exact mm value of the current text when it is complete (live, unrounded). */
    this.liveMm = this.parse.kind === 'complete' ? toMillimetres(this.parse.value, this.unit) : null;

    this.status = { kind: 'idle', code: null, message: '' };
    if (this.committedMm && options.initialText === undefined) {
      this.text = formatMmInUnit(this.committedMm, this.unit, this.decimals);
      this.parse = classifyInput(this.text);
      this.status = {
        kind: 'committed',
        code: CODE.OK,
        message: `已载入标准值 ${this.committedMm.toFractionString()} mm；显示按 ${this.decimals} 位小数四舍五入`,
      };
    } else {
      this._statusFromParse();
    }

    // Versioned server validation gate.
    this._requestSeq = 0;
    this.appliedServerVersion = 0;
    this.serverState = null;
  }

  on(event, fn) {
    if (!this._listeners.has(event)) this._listeners.set(event, new Set());
    this._listeners.get(event).add(fn);
    return () => this._listeners.get(event)?.delete(fn);
  }

  emit(event, payload) {
    for (const fn of this._listeners.get(event) ?? []) {
      try { fn(payload); } catch { /* listener errors must not break the field */ }
    }
  }

  _setStatus(kind, code, message) {
    this.status = { kind, code, message };
    this.emit('status', this.status);
  }

  _statusFromParse() {
    const p = this.parse;
    if (p.kind === 'complete') {
      this._setStatus('complete', p.code, p.message);
    } else if (p.kind === 'draft') {
      this._setStatus('draft', p.code, p.message);
    } else {
      this._setStatus('invalid', p.code, p.message);
    }
  }

  /** Forward a raw input event value. Never reformats `text` here (caret stays valid). */
  setText(raw) {
    this.text = String(raw);
    this.dirty = true;
    this.parse = classifyInput(this.text);
    this.liveMm = this.parse.kind === 'complete' ? toMillimetres(this.parse.value, this.unit) : null;
    this._statusFromParse();
    this.emit('change', this.snapshot());
    return this.parse;
  }

  /** The exact mm value currently represented by the field (committed or live complete draft). */
  currentMm() {
    if (this.dirty && this.parse.kind === 'complete') return this.liveMm;
    return this.committedMm;
  }

  /**
   * Commit on submit / blur / Enter. A complete text becomes the exact canonical mm value and
   * the editor text is replaced by the rounded display in the current unit. A draft/invalid
   * text is preserved untouched and no value is committed. Repeated commits of an already
   * formatted echo do NOT re-parse the rounded text (precision is never lost).
   */
  commit() {
    if (!this.dirty && this.committedMm) {
      return { ok: true, unchanged: true, mm: this.committedMm, text: this.text, unit: this.unit };
    }
    const p = this.parse;
    if (p.kind !== 'complete') {
      this._setStatus(p.kind === 'draft' ? 'draft' : 'invalid', p.code,
        p.kind === 'draft'
          ? `${p.message}（本次未提交，可继续输入或切换其他操作）`
          : `${p.message}（本次未提交）`);
      return { ok: false, kind: p.kind, code: p.code, message: p.message };
    }
    const mm = toMillimetres(p.value, this.unit);
    this.committedMm = mm;
    this.dirty = false;
    this.liveMm = null;
    this.text = formatMmInUnit(mm, this.unit, this.decimals);
    this.parse = classifyInput(this.text);
    this._setStatus('committed', CODE.OK,
      `已确认：标准值 ${mm.toFractionString()} mm；输入框按 ${this.decimals} 位小数（中点远离零）显示为 ${this.text}`);
    this.emit('commit', { ok: true, mm, text: this.text, unit: this.unit });
    this.emit('change', this.snapshot());
    return { ok: true, mm, text: this.text, unit: this.unit };
  }

  /**
   * Switch display unit.
   * - Non-empty draft/invalid editor content blocks the switch: unit is kept and the reason
   *   is explained (counterexample requirement).
   * - Complete fresh text is committed at exact precision first.
   * - Already-committed values are converted from the canonical mm Rational — the rounded
   *   display string is never re-parsed (recovery requirement).
   */
  switchUnit(next) {
    if (!this.units.includes(next)) {
      return { switched: false, blocked: true, reason: 'UNKNOWN_UNIT', message: `不支持的单位：${next}` };
    }
    if (next === this.unit) {
      return { switched: false, same: true, unit: this.unit, text: this.text };
    }

    if (this.dirty && this.text.length > 0 && this.parse.kind !== 'complete') {
      const reason = this.parse.message;
      const message = `无法切换到 ${UNIT_META[next].label}（${next}）：${reason} 已保留草稿“${this.text}”和原单位 ${this.unit}。`;
      this._setStatus('blocked', CODE.UNIT_SWITCH_BLOCKED, message);
      this.emit('unit-blocked', { from: this.unit, requested: next, text: this.text, code: this.parse.code });
      return { switched: false, blocked: true, unit: this.unit, requested: next, code: this.parse.code, message };
    }

    // Fold a complete fresh edit into the canonical exact value before converting.
    if (this.dirty && this.parse.kind === 'complete') {
      this.committedMm = toMillimetres(this.parse.value, this.unit);
      this.dirty = false;
      this.liveMm = null;
    }

    const previousUnit = this.unit;
    this.unit = next;
    if (this.committedMm) {
      this.text = formatMmInUnit(this.committedMm, next, this.decimals);
      this.parse = classifyInput(this.text);
    }
    this._setStatus('unit', CODE.OK,
      `单位已从 ${previousUnit} 切换为 ${next}；内部标准值仍为 ${this.committedMm ? this.committedMm.toFractionString() + ' mm' : '（空）'}，未按舍入显示反算。`);
    this.emit('unit-changed', { from: previousUnit, to: next, text: this.text, mm: this.committedMm });
    this.emit('change', this.snapshot());
    return { switched: true, unit: next, previousUnit, text: this.text, mm: this.committedMm };
  }

  /** Hydrate the canonical standard value (e.g. loaded from server data such as "1/3 mm"). */
  setCommittedMm(num, den = 1n, options = {}) {
    this.committedMm = Rational.of(num, den);
    if (options.unit && this.units.includes(options.unit)) this.unit = options.unit;
    this.dirty = false;
    this.liveMm = null;
    this.text = options.text ?? formatMmInUnit(this.committedMm, this.unit, this.decimals);
    this.parse = classifyInput(this.text);
    this._setStatus('committed', CODE.OK,
      `已载入标准值 ${this.committedMm.toFractionString()} mm（单位 ${this.unit}）`);
    this.emit('change', this.snapshot());
    return this.snapshot();
  }

  setMaxTextLength(n) {
    this.maxTextLength = Number.isInteger(n) && n > 0 ? n : null;
    this.emit('change', this.snapshot());
  }

  /**
   * Issue a versioned validation request through an injected async validator
   * `(payload) => serverResult`. Responses for anything but the newest request version are
   * discarded so an old validation can never overwrite the newer value/panel.
   */
  async requestValidation(validator, extra = {}) {
    const version = ++this._requestSeq;
    const payload = {
      version,
      text: this.text,
      unit: this.unit,
      decimals: this.decimals,
      maxTextLength: this.maxTextLength ?? undefined,
      ...extra,
    };
    const result = await validator(payload);
    return this.applyServerResult(version, result);
  }

  /** Apply a server result only if its version is the latest requested one. */
  applyServerResult(version, result) {
    if (version !== this._requestSeq || version < this.appliedServerVersion) {
      this.emit('server-stale', { version, latest: this._requestSeq, result });
      return { applied: false, stale: true, version, latestVersion: this._requestSeq };
    }
    this.appliedServerVersion = version;
    this.serverState = { version, ...result };
    this.emit('server-result', this.serverState);
    this.emit('change', this.snapshot());
    return { applied: true, stale: false, version, result: this.serverState };
  }

  snapshot() {
    return {
      text: this.text,
      unit: this.unit,
      decimals: this.decimals,
      maxTextLength: this.maxTextLength,
      parseKind: this.parse.kind,
      parseCode: this.parse.code,
      committedMm: this.committedMm ? this.committedMm.toFractionString() : null,
      committedMmRational: this.committedMm,
      liveMm: this.liveMm ? this.liveMm.toFractionString() : null,
      status: this.status,
      appliedServerVersion: this.appliedServerVersion,
      serverState: this.serverState,
    };
  }
}
