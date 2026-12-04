// 语言切换与草稿保存的核心逻辑。浏览器页面与 Node 检查共用，不依赖 DOM。

export const RTL_LOCALES = new Set(['ar', 'he', 'fa', 'ur']);

export function directionOf(locale) {
  return RTL_LOCALES.has(locale) ? 'rtl' : 'ltr';
}

export function interpolate(template, params = {}) {
  return String(template).replace(/\{(\w+)\}/g, (m, k) =>
    Object.prototype.hasOwnProperty.call(params, k) ? String(params[k]) : m);
}

// 校验错误只存 {code, params}，展示时才按当前语言包格式化，不保留旧语言字符串。
export function formatError(pack, error) {
  const templates = (pack && pack.errors) || {};
  const tpl = templates[error.code] || templates.unknown || String(error.code);
  return interpolate(tpl, error.params);
}

export function formatNumberValue(value, locale) {
  return new Intl.NumberFormat(locale).format(value);
}

const NUMBER_RE = /^[+-]?(\d+(\.\d+)?|\.\d+)([eE][+-]?\d+)?$/;

// 解析为标准数值；像 "12." 这种未完成的输入视为非法，但调用方应保留原始草稿。
export function parseCanonicalNumber(raw) {
  const text = String(raw).trim();
  if (text === '' || !NUMBER_RE.test(text)) {
    return { ok: false, error: { code: 'number', params: { raw: String(raw) } } };
  }
  const value = Number(text);
  if (!Number.isFinite(value)) {
    return { ok: false, error: { code: 'number', params: { raw: String(raw) } } };
  }
  return { ok: true, value };
}

export function validateNumber(raw, { min, max } = {}) {
  const parsed = parseCanonicalNumber(raw);
  if (!parsed.ok) return parsed;
  if (min !== undefined && parsed.value < min) {
    return { ok: false, error: { code: 'min', params: { min, value: parsed.value } } };
  }
  if (max !== undefined && parsed.value > max) {
    return { ok: false, error: { code: 'max', params: { max, value: parsed.value } } };
  }
  return parsed;
}

// 草稿字段：保存用户输入的原始字符串，绝不把解析后的标准值写回草稿。
export function createDraftField({ raw = '', validate = null } = {}) {
  let currentRaw = String(raw);
  let error = null;
  const runValidate = () => {
    if (!validate) { error = null; return; }
    const r = validate(currentRaw);
    error = r.ok ? null : r.error;
  };
  runValidate();
  return {
    getRaw: () => currentRaw,
    getError: () => error,
    setRaw(next) {
      currentRaw = String(next);
      runValidate();
      return error === null;
    },
    revalidate() {
      runValidate();
      return error;
    },
  };
}

// 语言管理器：连续切换时只有最后一次选择会被发布；下载失败保持旧语言并可重试。
export function createLocaleManager({ load, initialLocale = 'zh', initialPack = null }) {
  let state = {
    locale: initialLocale,
    pack: initialPack,
    status: initialPack ? 'ready' : 'empty',
    error: null,
  };
  let seq = 0;
  const listeners = new Set();
  const emit = () => { for (const fn of [...listeners]) fn(state); };
  const manager = {
    getState: () => state,
    subscribe(fn) { listeners.add(fn); return () => listeners.delete(fn); },
    async switchTo(locale) {
      const mySeq = ++seq;
      state = { ...state, status: 'loading', error: null };
      emit();
      let pack;
      try {
        pack = await load(locale);
      } catch (err) {
        if (mySeq !== seq) return { applied: false, stale: true };
        // 下载失败：保持旧语言，记录可重试的目标语言
        state = { ...state, status: 'error', error: { code: 'pack-load', params: { locale } } };
        emit();
        return { applied: false, error: err };
      }
      if (mySeq !== seq) return { applied: false, stale: true }; // 迟到的包不发布
      state = { locale, pack, status: 'ready', error: null };
      emit();
      return { applied: true };
    },
    async retry() {
      if (state.status !== 'error') return { applied: false };
      return manager.switchTo(state.error.params.locale);
    },
  };
  return manager;
}
