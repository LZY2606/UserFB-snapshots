import {
  createLocaleManager,
  createDraftField,
  directionOf,
  parseCanonicalNumber,
  validateNumber,
  formatError,
  formatNumberValue,
} from './i18n-core.js';

const $ = (sel) => document.querySelector(sel);

const demoSlow = $('#demo-slow');
const demoFail = $('#demo-fail');

function packUrl(locale) {
  const params = new URLSearchParams();
  if (demoSlow.checked) params.set('delay', '2000');
  if (demoFail.checked) params.set('fail', '1');
  const q = params.toString();
  return `/i18n/${locale}.json${q ? '?' + q : ''}`;
}

async function loadPack(locale) {
  const res = await fetch(packUrl(locale));
  if (!res.ok) throw new Error('pack http ' + res.status);
  return res.json();
}

let manager = null;
let currentDir = 'ltr';

function t(key) {
  const pack = manager ? manager.getState().pack : null;
  let cur = pack;
  for (const part of key.split('.')) cur = cur && cur[part];
  return typeof cur === 'string' ? cur : key;
}

// ---------- 嵌套路由：#/device/basic、#/device/network ----------
const routeTree = {
  device: {
    basic: { view: 'view-basic', nav: 'nav-basic' },
    network: { view: 'view-network', nav: 'nav-network' },
  },
};

function resolveRoute() {
  const segs = location.hash.replace(/^#\/?/, '').split('/').filter(Boolean);
  let node = routeTree;
  let leaf = null;
  for (const seg of segs) {
    const next = node[seg];
    if (!next) break;
    if (next.view) { leaf = next; break; }
    node = next;
  }
  return leaf || routeTree.device.basic;
}

// 只切换视图可见性，不重建 DOM：输入值、选择范围、滚动位置都保留。
function renderRoute() {
  const leaf = resolveRoute();
  document.querySelectorAll('.view').forEach((v) => { v.hidden = v.id !== leaf.view; });
  document.querySelectorAll('#nav a').forEach((a) => a.removeAttribute('aria-current'));
  const nav = document.getElementById(leaf.nav);
  if (nav) nav.setAttribute('aria-current', 'page');
}
window.addEventListener('hashchange', renderRoute);

// ---------- 表单 ----------
const fieldDefs = [
  { id: 'name', view: 'view-basic', kind: 'text', labelKey: 'form.name', phKey: 'form.namePh' },
  { id: 'sampleRate', view: 'view-basic', kind: 'number', min: 1, max: 48000, labelKey: 'form.sampleRate' },
  { id: 'threshold', view: 'view-basic', kind: 'number', min: 0, max: 100, labelKey: 'form.threshold' },
  { id: 'ip', view: 'view-network', kind: 'text', labelKey: 'form.ip', phKey: 'form.ipPh' },
  { id: 'port', view: 'view-network', kind: 'number', min: 1, max: 65535, labelKey: 'form.port' },
];

const fields = new Map(); // id -> {def, draft, input, errorEl, previewEl}
const composing = new Set(); // 正在进行输入法组合的控件

function buildForm() {
  for (const def of fieldDefs) {
    const wrap = document.createElement('div');
    wrap.className = 'field';
    const label = document.createElement('label');
    label.htmlFor = 'f-' + def.id;
    label.dataset.i18n = def.labelKey;
    const input = document.createElement('input');
    input.id = 'f-' + def.id;
    input.type = 'text';
    input.autocomplete = 'off';
    if (def.phKey) input.dataset.i18nPh = def.phKey;
    const errorEl = document.createElement('div');
    errorEl.className = 'error';
    wrap.append(label, input, errorEl);
    let previewEl = null;
    if (def.kind === 'number') {
      previewEl = document.createElement('div');
      previewEl.className = 'preview';
      wrap.append(previewEl);
    }
    document.getElementById(def.view).append(wrap);

    // 草稿保存原始字符串；数字校验只产生 {code, params}，不回写解析值。
    const draft = createDraftField({
      raw: '',
      validate: def.kind === 'number'
        ? (raw) => (raw.trim() === '' ? { ok: true } : validateNumber(raw, { min: def.min, max: def.max }))
        : null,
    });

    input.addEventListener('input', () => {
      draft.setRaw(input.value);
      renderFieldError(def.id);
      renderPreview(def.id);
    });
    input.addEventListener('compositionstart', () => composing.add(input));
    input.addEventListener('compositionend', () => {
      composing.delete(input);
      // 组合确认/取消后才应用新方向；value 已由浏览器提交，
      // 这里只读取、绝不再赋值，避免预编辑文字被重复提交。
      input.dir = currentDir;
      draft.setRaw(input.value);
      renderFieldError(def.id);
      renderPreview(def.id);
    });
    fields.set(def.id, { def, draft, input, errorEl, previewEl });
  }
  const saveBtn = document.createElement('button');
  saveBtn.type = 'button';
  saveBtn.id = 'save-btn';
  saveBtn.dataset.i18n = 'form.save';
  saveBtn.addEventListener('click', onSave);
  const savedEl = document.createElement('div');
  savedEl.id = 'saved-msg';
  document.getElementById('view-network').append(saveBtn, savedEl);
}

function renderFieldError(id) {
  const f = fields.get(id);
  const err = f.draft.getError();
  // 每次按当前语言包重新格式化，不保留旧语言字符串。
  f.errorEl.textContent = err ? formatError(manager.getState().pack, err) : '';
}

function renderPreview(id) {
  const f = fields.get(id);
  if (!f.previewEl) return;
  const raw = f.draft.getRaw().trim();
  const parsed = raw === '' ? null : parseCanonicalNumber(raw);
  f.previewEl.textContent = parsed && parsed.ok
    ? `${t('preview')}: ${formatNumberValue(parsed.value, manager.getState().locale)}`
    : '';
}

function onSave() {
  let ok = true;
  for (const [id, f] of fields) {
    f.draft.revalidate();
    renderFieldError(id);
    if (f.draft.getError()) ok = false;
  }
  const savedEl = $('#saved-msg');
  if (!ok) { savedEl.textContent = t('form.invalid'); return; }
  const parts = [];
  for (const f of fields.values()) {
    if (f.def.kind === 'number' && f.draft.getRaw().trim() !== '') {
      const v = Number(f.draft.getRaw().trim());
      parts.push(`${t(f.def.labelKey)} = ${formatNumberValue(v, manager.getState().locale)}`);
    }
  }
  savedEl.textContent = t('form.saved') + (parts.length ? ' — ' + parts.join(', ') : '');
}

// ---------- 帮助面板：展开状态独立于语言 ----------
let helpExpanded = false;
function renderHelp() {
  const toggle = $('#help-toggle');
  toggle.textContent = (helpExpanded ? '▾ ' : '▸ ') + t('help.toggle');
  toggle.setAttribute('aria-expanded', String(helpExpanded));
  $('#help-body').hidden = !helpExpanded;
}
$('#help-toggle').addEventListener('click', () => { helpExpanded = !helpExpanded; renderHelp(); });

// ---------- 状态栏（加载中 / 失败可重试） ----------
function renderStatus() {
  const s = manager.getState();
  const el = $('#status');
  el.textContent = '';
  if (s.status === 'loading') {
    el.textContent = t('status.loading');
  } else if (s.status === 'error') {
    const span = document.createElement('span');
    span.textContent = t('status.failed');
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.textContent = t('status.retry');
    btn.addEventListener('click', () => manager.retry());
    el.append(span, btn);
  }
}

// ---------- 语言切换：只更新文案、数字展示、方向 ----------
function applyI18n() {
  const { locale, pack } = manager.getState();
  if (!pack) return;
  const dir = directionOf(locale);
  currentDir = dir;
  document.documentElement.lang = locale;
  document.documentElement.dir = dir;
  document.querySelectorAll('[data-i18n]').forEach((el) => { el.textContent = t(el.dataset.i18n); });
  document.querySelectorAll('[data-i18n-ph]').forEach((el) => { el.placeholder = t(el.dataset.i18nPh); });
  for (const { input } of fields.values()) {
    // 输入法组合未结束时保留控件当前方向，组合结束后再改。
    if (!composing.has(input)) input.dir = dir;
  }
  for (const id of fields.keys()) {
    renderFieldError(id);
    renderPreview(id);
  }
  renderHelp();
  renderStatus();
}

document.querySelectorAll('.langbar button').forEach((btn) => {
  btn.addEventListener('click', () => manager.switchTo(btn.dataset.locale));
});

async function boot() {
  let zhPack;
  try {
    zhPack = await loadPack('zh');
  } catch {
    zhPack = {};
  }
  manager = createLocaleManager({ load: loadPack, initialLocale: 'zh', initialPack: zhPack });
  manager.subscribe(applyI18n);
  buildForm();
  renderRoute();
  applyI18n();
}
boot();
