// quantity-input.js
//
// Reusable quantity input component (browser native DOM + ES module).
//
// It is a thin, event-wired view over QuantityField (quantity-core.mjs), which holds the
// exact integer rational millimetre state. The critical UX contract:
//   * typing (including '-' , '.' , '1e-') never rewrites the input value, so the caret,
//     text selection, native replace-selection, paste and undo stack stay intact;
//   * drafts are shown as explanations, never coerced to 0 and never submitted;
//   * rounding to the configured decimals happens only on commit (Enter / button / blur)
//     and on unit switch;
//   * switching unit with a non-empty draft/invalid text is refused and the original unit
//     is kept with an explanation;
//   * unit conversions always derive from the exact committed mm Rational, never from the
//     rounded display text;
//   * server responses are version-gated inside QuantityField.
//
// Usage:
//   import { QuantityInput } from './quantity-input.js';
//   const qi = new QuantityInput(document.querySelector('#length-mount'), {
//     label: '导轨长度', unit: 'mm', decimals: 3,
//     validator: async (payload) => (await fetch('/api/validate', {...})).json(),
//   });

import { QuantityField, UNIT_META, UNIT_CODES, formatMmInUnit } from './quantity-core.mjs';

let instanceSeq = 0;

export class QuantityInput {
  constructor(host, options = {}) {
    this.options = options;
    this.host = typeof host === 'string' ? document.querySelector(host) : host;
    if (!this.host) {
      throw new Error('QuantityInput: host element not found: ' + String(host));
    }
    this.uid = `qi-${++instanceSeq}`;
    this.validator = typeof options.validator === 'function' ? options.validator : null;
    this._destroyed = false;
    this._unsubscribers = [];

    this.field = new QuantityField({
      units: options.units,
      unit: options.unit,
      decimals: options.decimals,
      maxTextLength: options.maxTextLength,
      initialText: options.initialText,
      initialMm: options.initialMm,
    });

    this._buildDom(options);
    this._wireEvents();
    this._subscribeField();
    this._render({ writeInput: true });

    if (typeof options.onReady === 'function') options.onReady(this);
  }

  // ------------------------------------------------------------------ DOM build

  _buildDom(options) {
    const root = document.createElement('div');
    root.className = 'qi';
    root.setAttribute('data-quantity-input', this.uid);
    if (options.variant) root.classList.add(`qi--${options.variant}`);
    this.root = root;

    const row = document.createElement('div');
    row.className = 'qi-row';

    if (options.label) {
      const label = document.createElement('label');
      label.className = 'qi-label';
      label.setAttribute('for', `${this.uid}-input`);
      label.textContent = options.label;
      root.appendChild(label);
    }

    const input = document.createElement('input');
    input.type = 'text';
    input.className = 'qi-input';
    input.id = `${this.uid}-input`;
    input.name = options.name || 'quantity';
    input.autocomplete = 'off';
    input.spellcheck = false;
    input.setAttribute('inputmode', 'decimal');
    input.placeholder = options.placeholder || '输入长度，如 25.4、1e-3';
    input.setAttribute('aria-describedby', `${this.uid}-status ${this.uid}-values`);
    if (options.maxTextLength) {
      input.setAttribute('maxlength', String(options.maxTextLength));
    }
    this.input = input;
    row.appendChild(input);

    const select = document.createElement('select');
    select.className = 'qi-unit';
    select.id = `${this.uid}-unit`;
    select.setAttribute('aria-label', options.unitLabel || '显示单位');
    for (const code of this.field.units) {
      const meta = UNIT_META[code] || { code, label: code };
      const option = document.createElement('option');
      option.value = code;
      option.textContent = code === 'inch'
        ? `${meta.code} · ${meta.label}（1 inch = 25.4 mm）`
        : `${meta.code} · ${meta.label}`;
      if (code === this.field.unit) option.selected = true;
      select.appendChild(option);
    }
    this.select = select;
    row.appendChild(select);

    if (options.commitButton !== false) {
      const button = document.createElement('button');
      button.type = 'button';
      button.className = 'qi-commit';
      button.textContent = options.commitLabel || '确认';
      button.setAttribute('aria-label', options.commitLabel || '确认输入并按小数位显示');
      this.button = button;
      row.appendChild(button);
    }

    root.appendChild(row);

    const status = document.createElement('div');
    status.className = 'qi-status qi-status--idle';
    status.id = `${this.uid}-status`;
    status.setAttribute('role', 'status');
    status.setAttribute('aria-live', 'polite');
    this.statusEl = status;
    root.appendChild(status);

    const values = document.createElement('dl');
    values.className = 'qi-values';
    values.id = `${this.uid}-values`;
    this.valueRows = {};
    const rows = [
      ['text', '输入文本（可编辑）', 'qi-r-text'],
      ['unit', '显示单位', 'qi-r-unit'],
      ['standard', '标准值（mm，整数分子/分母）', 'qi-r-standard'],
      ['live', '当前文本精确解析（未提交）', 'qi-r-live'],
      ['preview', '提交/失焦后显示（四舍五入）', 'qi-r-preview'],
    ];
    for (const [key, term, cls] of rows) {
      const wrap = document.createElement('div');
      wrap.className = 'qi-value-row';
      const dt = document.createElement('dt');
      dt.textContent = term;
      const dd = document.createElement('dd');
      dd.className = cls;
      wrap.appendChild(dt);
      wrap.appendChild(dd);
      values.appendChild(wrap);
      this.valueRows[key] = dd;
    }
    root.appendChild(values);

    this.host.appendChild(root);
  }

  // ------------------------------------------------------------------ events

  _onInput = () => {
    // Deliberately do NOT write back to input.value here: the browser keeps the caret and
    // selection, and the native undo/paste/selection-replacement behavior stays intact.
    this.field.setText(this.input.value);
    this._renderValues();
    this._renderStatus();
    this._dispatchDomEvent('qi:input', this.field.snapshot());
  };

  _onKeyDown = (event) => {
    if (event.key === 'Enter') {
      event.preventDefault();
      this.submit('enter').catch((err) => this._handleError(err));
    }
  };

  _onBlur = () => {
    // Blur is a commit occasion per the spec; drafts stay in the box and remain editable.
    this.submit('blur').catch((err) => this._handleError(err));
  };

  _onUnitChange = () => {
    const requested = this.select.value;
    const result = this.field.switchUnit(requested);
    if (!result.switched) {
      // Draft/invalid blocked the switch: restore the select to the kept original unit.
      this.select.value = this.field.unit;
    }
    this._render({ writeInput: result.switched });
    this._dispatchDomEvent('qi:unit', result);
    if (!result.switched && result.blocked && typeof this.options.onUnitBlocked === 'function') {
      this.options.onUnitBlocked(result, this);
    }
  };

  _onCommitClick = () => {
    this.submit('button').catch((err) => this._handleError(err));
  };

  _wireEvents() {
    this.input.addEventListener('input', this._onInput);
    this.input.addEventListener('keydown', this._onKeyDown);
    this.input.addEventListener('blur', this._onBlur);
    this.select.addEventListener('change', this._onUnitChange);
    if (this.button) this.button.addEventListener('click', this._onCommitClick);
  }

  _subscribeField() {
    this._unsubscribers.push(this.field.on('status', () => this._renderStatus()));
    this._unsubscribers.push(this.field.on('change', () => this._renderValues()));
    this._unsubscribers.push(this.field.on('server-result', (state) => {
      this._renderStatus();
      this._renderValues();
      this._dispatchDomEvent('qi:server-result', state);
      this.options.onServerResult?.(state, this);
    }));
    this._unsubscribers.push(this.field.on('server-stale', (info) => {
      this._dispatchDomEvent('qi:server-stale', info);
      this.options.onServerStale?.(info, this);
    }));
    this._unsubscribers.push(this.field.on('unit-blocked', (payload) => {
      this._dispatchDomEvent('qi:unit-blocked', payload);
    }));
  }

  // ------------------------------------------------------------------ rendering

  _render({ writeInput = false } = {}) {
    if (writeInput && this.input.value !== this.field.text) {
      this.input.value = this.field.text;
      this._moveCaretToEnd();
    }
    if (this.select.value !== this.field.unit) {
      this.select.value = this.field.unit;
    }
    if (this.field.maxTextLength != null) {
      this.input.setAttribute('maxlength', String(this.field.maxTextLength));
      try { this.input.maxLength = this.field.maxTextLength; } catch { /* read-only shim */ }
    }
    this._renderStatus();
    this._renderValues();
  }

  _renderStatus() {
    const status = this.field.status;
    this.statusEl.textContent = status.message || '';
    this.statusEl.className = `qi-status qi-status--${status.kind || 'idle'}`;
    this.statusEl.dataset.kind = status.kind || 'idle';
  }

  _renderValues() {
    const f = this.field;
    const meta = UNIT_META[f.unit] || { label: f.unit };
    this.valueRows.text.textContent = f.text === '' ? '（空）' : f.text;
    this.valueRows.unit.textContent = f.unit === 'inch'
      ? `${f.unit} · ${meta.label}（1 inch = 25.4 mm）`
      : `${f.unit} · ${meta.label}`;

    if (f.committedMm) {
      const mm = f.committedMm;
      this.valueRows.standard.textContent = `${mm.toFractionString()} mm`;
      this.valueRows.standard.title = `精确小数（最多12位）：${mm.toFixed(12)} mm`;
      this.valueRows.standard.classList.add('qi-rational');
    } else {
      this.valueRows.standard.textContent = '（尚未确认标准值）';
      this.valueRows.standard.title = '';
      this.valueRows.standard.classList.remove('qi-rational');
    }

    if (f.dirty && f.liveMm) {
      this.valueRows.live.textContent =
        `${f.liveMm.toFractionString()} mm（当前文本按 ${f.unit} 解析，未提交、未舍入）`;
    } else if (f.parse.kind === 'draft') {
      this.valueRows.live.textContent = '草稿：尚未形成完整数字';
    } else {
      this.valueRows.live.textContent = '—';
    }

    let preview = '—';
    const mmForPreview = f.dirty && f.liveMm ? f.liveMm : f.committedMm;
    if (mmForPreview) {
      preview = `${formatMmInUnit(mmForPreview, f.unit, f.decimals)} ${f.unit}（${f.decimals} 位小数，中点远离零，去尾零）`;
    }
    this.valueRows.preview.textContent = preview;
  }

  _moveCaretToEnd() {
    try {
      const len = this.input.value.length;
      if (typeof this.input.setSelectionRange === 'function') {
        this.input.setSelectionRange(len, len);
      } else if ('selectionStart' in this.input) {
        this.input.selectionStart = len;
        this.input.selectionEnd = len;
      }
    } catch { /* some DOM shims do not implement selection */ }
  }

  _dispatchDomEvent(name, detail) {
    if (typeof document === 'undefined' || typeof CustomEvent !== 'function') return;
    try {
      this.root.dispatchEvent(new CustomEvent(name, { detail, bubbles: true }));
    } catch { /* ignore */ }
  }

  _handleError(err) {
    this.statusEl.textContent = `服务校验调用失败：${err?.message || err}（本地精确值不受影响）`;
    this.statusEl.className = 'qi-status qi-status--error';
    this.options.onServerError?.(err, this);
    this._dispatchDomEvent('qi:server-error', { message: String(err?.message || err) });
  }

  // ------------------------------------------------------------------ public API

  /** Forward an external text change (scenario loaders / tests). Does not touch selection. */
  setText(text) {
    this.input.value = String(text);
    this.field.setText(this.input.value);
    this._render();
    return this.field.parse;
  }

  /** Programmatic unit switch with the same blocking rule as the select change. */
  switchUnit(unit) {
    const result = this.field.switchUnit(unit);
    if (!result.switched) this.select.value = this.field.unit;
    else this.select.value = this.field.unit;
    this._render({ writeInput: result.switched });
    return result;
  }

  /**
   * Commit (blur/Enter/button). A fresh edit is committed at exact precision and the raw
   * typed text (NOT the rounded echo) is sent to the injected validator, so the server
   * validates the user's input and compares constraints against the exact rational.
   * Repeated submits of an already-formatted echo (e.g. blur followed by the button click)
   * are local no-ops and do not issue another request.
   */
  async submit(source = 'api') {
    const rawText = this.field.text;
    const result = this.field.commit();
    this._render({ writeInput: result.ok });
    this._dispatchDomEvent('qi:submit', { source, ...result });
    if (this.validator && result.ok && !result.unchanged) {
      const serverOutcome = await this.field.requestValidation(this.validator, { text: rawText });
      this._render();
      return { ...result, server: serverOutcome };
    }
    return result;
  }

  /** Explicitly re-run server validation against the current editor text (version-gated). */
  async validateNow() {
    if (!this.validator) throw new Error('QuantityInput: no validator configured');
    const outcome = await this.field.requestValidation(this.validator);
    this._render();
    return outcome;
  }

  /** Fetch server constraints (e.g. GET /api/config) and apply the text length constraint. */
  applyServerConstraints(constraints = {}) {
    if (Number.isInteger(constraints.maxTextLength)) {
      this.field.setMaxTextLength(constraints.maxTextLength);
      this.input.setAttribute('maxlength', String(constraints.maxTextLength));
      try { this.input.maxLength = constraints.maxTextLength; } catch { /* shim */ }
    }
    this._render();
    return this.field.snapshot();
  }

  getState() {
    return this.field.snapshot();
  }

  focus() {
    this.input.focus?.();
  }

  destroy() {
    if (this._destroyed) return;
    this._destroyed = true;
    this.input.removeEventListener('input', this._onInput);
    this.input.removeEventListener('keydown', this._onKeyDown);
    this.input.removeEventListener('blur', this._onBlur);
    this.select.removeEventListener('change', this._onUnitChange);
    if (this.button) this.button.removeEventListener('click', this._onCommitClick);
    for (const off of this._unsubscribers) off();
    this.root.remove();
  }
}

export { QuantityField, Rational, classifyInput, UNIT_CODES, UNIT_META } from './quantity-core.mjs';
