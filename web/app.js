/* DeviceFlow prototype — vanilla JS SPA (no build step, no dependencies). */
'use strict';

const DEMO_FLOW_ID = 'flow_demo_device_setup';

/* ---------------- utilities ---------------- */

const $ = (sel, root = document) => root.querySelector(sel);
const $$ = (sel, root = document) => Array.from(root.querySelectorAll(sel));

function esc(v) {
  return String(v == null ? '' : v)
    .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;').replace(/'/g, '&#39;');
}

function uid(prefix) {
  return prefix + '_' + Date.now().toString(36) + Math.random().toString(36).slice(2, 8);
}

function deepClone(v) {
  return JSON.parse(JSON.stringify(v));
}

function fmtVal(v) {
  if (v === true) return 'true';
  if (v === false) return 'false';
  if (v == null) return 'null';
  return String(v);
}

function shortId(id) {
  if (!id) return '';
  return id.length > 16 ? '…' + id.slice(-10) : id;
}

function fmtTime(iso) {
  if (!iso) return '';
  const d = new Date(iso);
  if (isNaN(d.getTime())) return iso;
  return d.toLocaleTimeString('zh-CN', { hour12: false, hour: '2-digit', minute: '2-digit', second: '2-digit' });
}

function parseScalar(text) {
  const t = String(text).trim();
  if (t === 'true') return true;
  if (t === 'false') return false;
  if (/^-?\d+$/.test(t)) return Number(t);
  return t;
}

async function api(method, path, body) {
  const opts = { method, headers: {} };
  if (body !== undefined) {
    opts.headers['Content-Type'] = 'application/json';
    opts.body = JSON.stringify(body);
  }
  const res = await fetch(path, opts);
  let data = null;
  try { data = await res.json(); } catch (_) { /* non-json */ }
  if (!res.ok) {
    const msg = (data && data.error && data.error.message) || ('请求失败：HTTP ' + res.status);
    const err = new Error(msg);
    err.status = res.status;
    err.data = data;
    throw err;
  }
  return data;
}

let toastTimer = null;
function toast(message, kind = 'info') {
  const el = $('#toast');
  el.textContent = '';
  const icon = kind === 'success' ? '✓ ' : kind === 'error' ? '✕ ' : '• ';
  el.textContent = icon + message;
  el.className = 'toast ' + (kind === 'info' ? '' : kind);
  el.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { el.hidden = true; }, 3600);
}

async function copyText(text) {
  try {
    await navigator.clipboard.writeText(text);
    toast('已复制请求 ID', 'success');
  } catch (_) {
    const ta = document.createElement('textarea');
    ta.value = text;
    document.body.appendChild(ta);
    ta.select();
    try { document.execCommand('copy'); toast('已复制请求 ID', 'success'); }
    catch { toast('复制失败，请手动选择', 'error'); }
    ta.remove();
  }
}

/* ---------------- state ---------------- */

const state = {
  tab: 'player',
  healthOk: false,
  flows: [],
  editorFlowId: null,
  editing: null,
  editorError: null,
  sessions: [],
  current: null,          // SessionView
  selectedStepId: null,  // step being viewed (review selection)
  inspTab: 'collector',  // vars | trace | collector
  collFilter: 'all',
  autoConfirm: false,
  busy: false,
  busyButtonId: null,
};

/* ---------------- routing / tabs ---------------- */

function applyHashTab() {
  const h = location.hash || '';
  state.tab = h.startsWith('#/editor') ? 'editor' : 'player';
  $$('.tab-btn').forEach(b => b.classList.toggle('active', b.dataset.tab === state.tab));
  $('#editor-root').hidden = state.tab !== 'editor';
  $('#player-root').hidden = state.tab !== 'player';
  if (state.tab === 'editor') {
    if (!state.editing && state.flows.length > 0) {
      editorSelectFlow(state.flows[0].id);
      return;
    }
    renderEditor();
  } else {
    renderPlayer();
  }
}

function switchTab(t) {
  const target = t === 'editor' ? '#/editor' : '#/player';
  if (location.hash === target) applyHashTab();
  else location.hash = target;
}

window.addEventListener('hashchange', applyHashTab);

/* ---------------- init ---------------- */

async function init() {
  document.addEventListener('click', onClick);
  document.addEventListener('input', onFieldInput);
  document.addEventListener('change', onFieldChange);

  try {
    await api('GET', '/api/health');
    state.healthOk = true;
    $('#health').classList.add('ok');
    $('#health-text').textContent = 'Go 服务已连接 · 本地存储';
  } catch (_) {
    state.healthOk = false;
    $('#health').classList.add('bad');
    $('#health-text').textContent = '无法连接 Go 服务';
  }

  try {
    const data = await api('GET', '/api/flows');
    state.flows = data.flows || [];
  } catch (e) {
    toast('加载流程失败：' + e.message, 'error');
  }
  renderEditor();

  await initPlayerSession();
  applyHashTab();
}

async function initPlayerSession() {
  try {
    const data = await api('GET', '/api/sessions');
    state.sessions = data.sessions || [];
    if (state.sessions.length > 0) {
      await loadSession(state.sessions[0].id, { initial: true });
    } else {
      try { await api('POST', '/api/flows/demo'); } catch (_) {}
      const view = await api('POST', '/api/sessions', { flowId: DEMO_FLOW_ID });
      state.current = view;
      state.selectedStepId = view.session.steps[0] && view.session.steps[0].id;
      state.inspTab = 'collector';
      await refreshSessions();
    }
  } catch (e) {
    toast('加载播放会话失败：' + e.message, 'error');
  }
  renderPlayer();
}

async function refreshSessions() {
  try {
    const data = await api('GET', '/api/sessions');
    state.sessions = data.sessions || [];
  } catch (_) {}
}

async function loadSession(id, opts = {}) {
  const view = await api('GET', '/api/sessions/' + encodeURIComponent(id));
  state.current = view;
  const head = activeHead(view);
  state.selectedStepId = head ? head.id : (view.session.steps[0] && view.session.steps[0].id);
  if (opts.initial) state.inspTab = 'collector';
  renderPlayer();
}

async function refreshCurrent() {
  if (!state.current) return;
  const id = state.current.session.id;
  const view = await api('GET', '/api/sessions/' + encodeURIComponent(id));
  state.current = view;
  renderPlayer();
  updateTopBadge();
}

/* ---------------- derived selectors ---------------- */

function activeBranch(view) {
  return view.branches.find(b => b.id === view.session.activeBranchId) || view.branches[0];
}

function activeHead(view) {
  const b = activeBranch(view);
  if (!b) return null;
  return view.session.steps.find(s => s.id === b.headStepId) || null;
}

function viewedStep(view = state.current) {
  if (!view) return null;
  if (state.selectedStepId) {
    const st = view.session.steps.find(s => s.id === state.selectedStepId);
    if (st) return st;
  }
  return activeHead(view);
}

function pageOf(view, pageId) {
  return view.session.flow.pages.find(p => p.id === pageId) || null;
}

function pageTitle(view, pageId) {
  const p = pageOf(view, pageId);
  return p ? p.title : pageId;
}

function branchClass(view, step) {
  if (step.branchId === 'main') return 'branch-main';
  const idx = view.branches.findIndex(b => b.id === step.branchId);
  return 'bc-' + Math.max(1, idx);
}

function isBranchFirst(view, step) {
  const first = view.session.steps
    .filter(s => s.branchId === step.branchId)
    .sort((a, b) => a.seq - b.seq)[0];
  return first && first.id === step.id && step.branchId !== 'main';
}

function updateTopBadge() {
  const n = state.current ? state.current.requests.filter(r => r.status === 'pending').length : 0;
  const badge = $('#top-pending-badge');
  if (n > 0) { badge.hidden = false; badge.textContent = String(n); }
  else badge.hidden = true;
}

/* ---------------- body rendering ---------------- */

function formatBody(text, vars) {
  let s = esc(text == null ? '' : text);
  s = s.replace(/`([^`\n]+)`/g, (_, c) => `<code>${c}</code>`);
  s = s.replace(/\*\*([^*]+)\*\*/g, '<strong>$1</strong>');
  s = s.replace(/\{\{\s*([A-Za-z0-9_]+)\s*\}\}/g, (m, id) => {
    if (vars && Object.prototype.hasOwnProperty.call(vars, id)) {
      return `<span class="var-pill" title="变量 ${esc(id)}">${esc(fmtVal(vars[id]))}</span>`;
    }
    return `<span class="var-pill" title="未定义变量">${esc(id)}</span>`;
  });
  return s;
}

function snapSummary(snap) {
  if (!snap) return '{}';
  const keys = Object.keys(snap);
  if (keys.length === 0) return '{}';
  return '{ ' + keys.map(k => `${k}=${fmtVal(snap[k])}`).join(', ') + ' }';
}

/* ================================================================
   EDITOR
   ================================================================ */

function renderEditor() {
  const root = $('#editor-root');
  if (!state.editing) {
    root.innerHTML = `
      <div class="editor-sidebar">
        <div class="panel">
          <div class="panel-head"><h2>流程库</h2></div>
          <div class="flow-list" id="flow-list"></div>
        </div>
      </div>
      <div class="empty-state panel">
        <div class="es-ico">🧩</div>
        <h2>开始编排设备设置流程</h2>
        <p>在 Go 服务中保存页面、按钮、整数/布尔变量与条件跳转。<br/>动作仅限：赋值（整数/布尔）、页面跳转、发出带唯一 ID 的模拟设备请求。</p>
        <div class="empty-actions">
          <button class="btn btn-primary" data-act="new-flow">＋ 新建流程</button>
          <button class="btn" data-act="load-demo">载入示例：智能台灯配网</button>
        </div>
      </div>`;
    renderFlowList();
    return;
  }
  root.innerHTML = editorShellHTML();
  renderFlowList();
  const main = $('#editor-main');
  main.innerHTML = editorMainHTML();
}

function renderFlowList() {
  const box = $('#flow-list');
  if (!box) return;
  if (state.flows.length === 0) {
    box.innerHTML = `<div class="hint" style="padding:6px 4px">还没有流程。</div>`;
    return;
  }
  box.innerHTML = state.flows.map(f => `
    <button class="flow-card ${f.id === state.editorFlowId ? 'active' : ''}" data-act="select-flow" data-id="${esc(f.id)}">
      <div class="fc-name">${esc(f.name || f.id)}</div>
      <div class="fc-meta">${f.pages.length} 页 · ${f.variables.length} 变量 · v${f.version || 1}</div>
    </button>`).join('');
}

function editorShellHTML() {
  return `
    <aside class="editor-sidebar">
      <div class="panel">
        <div class="panel-head">
          <h2>流程库</h2>
          <span class="spacer"></span>
          <button class="btn btn-sm btn-primary" data-act="new-flow">＋ 新建</button>
        </div>
        <div class="flow-list">${state.flows.map(f => `
          <button class="flow-card ${f.id === state.editorFlowId ? 'active' : ''}" data-act="select-flow" data-id="${esc(f.id)}">
            <div class="fc-name">${esc(f.name || f.id)}</div>
            <div class="fc-meta">${f.pages.length} 页 · ${f.variables.length} 变量 · v${f.version || 1}</div>
          </button>`).join('')}
          ${state.flows.length === 0 ? '<div class="hint" style="padding:6px 4px">还没有流程。</div>' : ''}
        </div>
      </div>
      <div class="panel panel-body" style="gap:8px">
        <button class="btn btn-sm" data-act="load-demo">↺ 载入/恢复示例流程</button>
        <div class="hint">所有定义由 Go 服务持久化到 <code>DATA_DIR</code>（默认 <code>./data</code>）。播放会话保存流程快照，编辑流程不会改写历史播放。</div>
      </div>
    </aside>
    <div class="editor-main" id="editor-main"></div>`;
}

function editorMainHTML() {
  const E = state.editing;
  return `
    <div class="editor-toolbar panel" style="margin:0">
      <input class="title-input" data-edit="flow-name" value="${esc(E.name)}" placeholder="流程名称" aria-label="流程名称" />
      <span class="save-state" id="save-state">${state.editorError ? '保存失败' : '编辑中（未保存）'}</span>
      <span class="spacer" style="flex:1"></span>
      <button class="btn btn-sm" data-act="reload-editor" title="放弃未保存修改，重新读取服务端">↺ 重读</button>
      <button class="btn btn-sm btn-danger" data-act="delete-flow">删除</button>
      <button class="btn btn-sm" data-act="save-flow">保存</button>
      <button class="btn btn-sm btn-primary" data-act="save-play">保存并播放 →</button>
    </div>
    ${state.editorError ? `<div class="editor-error">⚠ ${esc(state.editorError)}</div>` : ''}

    <div class="section-card">
      <div class="sc-head"><h2>流程设置</h2></div>
      <div class="sc-body">
        <div class="field">
          <label>流程说明</label>
          <textarea class="textarea" data-edit="flow-desc" rows="2" placeholder="这个原型演示什么设备流程？">${esc(E.description || '')}</textarea>
        </div>
        <div class="field" style="max-width:320px">
          <label>起始页面</label>
          <select class="select" data-edit="start-page">
            ${E.pages.map(p => `<option value="${esc(p.id)}" ${p.id === E.startPageId ? 'selected' : ''}>${esc(p.title)}（${esc(p.id)}）</option>`).join('')}
          </select>
        </div>
      </div>
    </div>

    <div class="section-card">
      <div class="sc-head">
        <h2>变量（仅整数 / 布尔）</h2>
        <span class="hint">条件与赋值表达式引用变量 id</span>
        <span class="spacer" style="flex:1"></span>
        <button class="btn btn-sm" data-act="add-var">＋ 添加变量</button>
      </div>
      <div class="sc-body">
        ${E.variables.length === 0 ? '<div class="empty-hint">尚未定义变量。条件跳转和赋值都需要变量。</div>' : E.variables.map((v, i) => `
          <div class="var-row">
            <input class="input" data-edit="var-name:${i}" value="${esc(v.name)}" placeholder="显示名，如 信号强度" />
            <input class="input input-mono" data-edit="var-id:${i}" value="${esc(v.id)}" placeholder="id，如 rssi" />
            <select class="select" data-edit="var-type:${i}">
              <option value="int" ${v.type === 'int' ? 'selected' : ''}>整数 int</option>
              <option value="bool" ${v.type === 'bool' ? 'selected' : ''}>布尔 bool</option>
            </select>
            <button class="icon-btn" data-act="del-var" data-i="${i}" title="删除变量">✕</button>
          </div>
          <div class="var-row" style="grid-template-columns: 1fr 120px 1fr; margin-top:-4px">
            <span class="hint">初始值</span>
            ${v.type === 'int'
              ? `<input class="input input-mono" data-edit="var-init:${i}" value="${esc(String(v.initial ?? 0))}" inputmode="numeric" />`
              : `<select class="select" data-edit="var-init-bool:${i}">
                   <option value="true" ${v.initial === true ? 'selected' : ''}>true</option>
                   <option value="false" ${v.initial !== true ? 'selected' : ''}>false</option>
                 </select>`}
            <span class="hint">${esc(v.description || '')}</span>
          </div>`).join('')}
      </div>
    </div>

    <div class="section-card">
      <div class="sc-head">
        <h2>页面与按钮</h2>
        <span class="hint">按钮动作按声明顺序执行；条件在点击前快照上求值</span>
        <span class="spacer" style="flex:1"></span>
        <button class="btn btn-sm btn-primary" data-act="add-page">＋ 添加页面</button>
      </div>
      <div class="sc-body">
        ${E.pages.map((p, pi) => pageEditorHTML(E, p, pi)).join('')}
      </div>
    </div>

    <datalist id="cmd-catalog">
      <option value="device.scan">扫描设备</option>
      <option value="device.connect">连接设备</option>
      <option value="device.pair">配对设备</option>
      <option value="device.configure">下发配置</option>
      <option value="device.reset">重置设备</option>
      <option value="device.finalize">完成设置</option>
    </datalist>
  `;
}

function pageEditorHTML(E, p, pi) {
  return `
    <div class="page-card">
      <div class="pc-head">
        <span class="page-index">${pi + 1}</span>
        <input class="input pc-title-input" data-edit="page-title:${pi}" value="${esc(p.title)}" placeholder="页面标题" />
        <input class="input input-mono pc-id-input" data-edit="page-id:${pi}" value="${esc(p.id)}" placeholder="page-id" />
        <button class="icon-btn" data-act="move-page" data-pi="${pi}" data-dir="-1" title="上移" ${pi === 0 ? 'disabled' : ''}>↑</button>
        <button class="icon-btn" data-act="move-page" data-pi="${pi}" data-dir="1" title="下移" ${pi === E.pages.length - 1 ? 'disabled' : ''}>↓</button>
        <button class="icon-btn" data-act="del-page" data-pi="${pi}" title="删除页面">✕</button>
      </div>
      <div class="pc-body">
        <textarea class="textarea" data-edit="page-body:${pi}" rows="3" placeholder="页面正文，可用 {{变量id}} 插入变量值；支持行内代码与 **加粗**">${esc(p.body || '')}</textarea>
        <div class="btn-row">
          <strong style="font-size:12px;color:var(--muted)">按钮（${p.buttons.length}）</strong>
          <span class="spacer" style="flex:1"></span>
          <button class="btn btn-sm" data-act="add-button" data-pi="${pi}">＋ 添加按钮</button>
        </div>
        ${p.buttons.map((b, bi) => buttonEditorHTML(E, p, pi, b, bi)).join('')}
      </div>
    </div>`;
}

function buttonEditorHTML(E, p, pi, b, bi) {
  return `
    <div class="button-card">
      <div class="bc-head">
        <input class="input" data-edit="btn-label:${pi}:${bi}" value="${esc(b.label)}" placeholder="按钮文案" />
        <select class="select" data-edit="btn-style:${pi}:${bi}">
          ${['primary', 'secondary', 'danger', 'ghost'].map(s =>
            `<option value="${s}" ${(b.style || 'primary') === s ? 'selected' : ''}>${{ primary: '主按钮', secondary: '次按钮', danger: '危险', ghost: '文字' }[s]}</option>`).join('')}
        </select>
        <button class="icon-btn" data-act="del-button" data-pi="${pi}" data-bi="${bi}" title="删除按钮">✕</button>
      </div>
      <div class="action-list">
        ${b.actions.map((a, ai) => actionEditorHTML(E, pi, bi, a, ai, b.actions.length)).join('')}
        ${b.actions.length === 0 ? '<div class="empty-hint" style="padding:8px">此按钮还没有动作；播放时点击将停留本页并记录一步。</div>' : ''}
      </div>
      <div class="btn-row">
        <span class="hint">添加动作（按顺序执行）：</span>
        <button class="btn btn-xs" data-act="add-action" data-pi="${pi}" data-bi="${bi}" data-kind="set">① 赋值</button>
        <button class="btn btn-xs" data-act="add-action" data-pi="${pi}" data-bi="${bi}" data-kind="goto">② 跳转</button>
        <button class="btn btn-xs" data-act="add-action" data-pi="${pi}" data-bi="${bi}" data-kind="request">③ 设备请求</button>
      </div>
    </div>`;
}

function actionEditorHTML(E, pi, bi, a, ai, actionCount) {
  const kind = a.kind || 'set';
  let fields = '';
  if (kind === 'set') {
    const v = E.variables.find(x => x.id === a.varId);
    if (v && v.type === 'bool') {
      fields = `
        <div class="field"><label>布尔变量 ${esc(v.name)}</label>
          <select class="select" data-edit="act-setbool:${pi}:${bi}:${ai}">
            <option value="true" ${a.value === true ? 'selected' : ''}>true</option>
            <option value="false" ${a.value !== true ? 'selected' : ''}>false</option>
          </select></div>`;
    } else {
      const raw = a.expr ? a.expr : (a.value === undefined || a.value === null ? '' : String(a.value));
      fields = `
        <div class="field" style="grid-column: span 2"><label>整数值或表达式（可引用变量，如 <code>attempts + 1</code>）</label>
          <input class="input input-mono" data-edit="act-setvalue:${pi}:${bi}:${ai}" value="${esc(raw)}" placeholder="例如 1 或 rssi + 6" /></div>`;
    }
    fields = `
      <div class="field"><label>赋值目标</label>
        <select class="select" data-edit="act-var:${pi}:${bi}:${ai}">
          ${E.variables.map(v => `<option value="${esc(v.id)}" ${a.varId === v.id ? 'selected' : ''}>${esc(v.name)}（${v.id} · ${v.type}）</option>`).join('')}
        </select></div>` + fields;
  } else if (kind === 'goto') {
    fields = `
      <div class="field"><label>目标页面</label>
        <select class="select" data-edit="act-page:${pi}:${bi}:${ai}">
          ${E.pages.map(p => `<option value="${esc(p.id)}" ${a.pageId === p.id ? 'selected' : ''}>${esc(p.title)}（${esc(p.id)}）</option>`).join('')}
        </select></div>
      <div class="field"><label>条件表达式（留空 = 无条件）</label>
        <input class="input input-mono" data-edit="act-cond:${pi}:${bi}:${ai}" value="${esc(a.condition || '')}" placeholder="例如 rssi &gt;= -60 或 x == 0" /></div>
      <div class="hint" style="grid-column:1/-1">条件使用<b>本步点击前</b>的变量快照求值；同一按钮内的赋值按声明顺序生效，但不改变本次跳转判定。多个跳转动作按顺序取第一个条件为真者。</div>`;
  } else if (kind === 'request') {
    const params = Object.entries(a.params || {});
    fields = `
      <div class="field"><label>设备命令</label>
        <input class="input input-mono" list="cmd-catalog" data-edit="act-cmd:${pi}:${bi}:${ai}" value="${esc(a.command || '')}" placeholder="device.connect" /></div>
      <div class="field"><label>说明（收集器中展示）</label>
        <input class="input" data-edit="act-detail:${pi}:${bi}:${ai}" value="${esc(a.detail || '')}" placeholder="如 智能台灯 LAMP-07" /></div>
      <div class="field" style="grid-column:1/-1"><label>请求参数（可选，整数/布尔/字符串）</label>
        <div class="param-rows" data-params="${pi}:${bi}:${ai}">
          ${params.map(([k, v], idx) => `
            <div class="param-row">
              <input class="input input-mono pk" placeholder="参数名" value="${esc(k)}" data-pidx="${idx}" />
              <input class="input input-mono pv" placeholder="值" value="${esc(fmtVal(v))}" data-pidx="${idx}" />
              <button class="icon-btn" data-act="del-param" data-pi="${pi}" data-bi="${bi}" data-ai="${ai}" data-idx="${idx}">✕</button>
            </div>`).join('')}
        </div>
        <button class="btn btn-xs" data-act="add-param" data-pi="${pi}" data-bi="${bi}" data-ai="${ai}" style="align-self:flex-start;margin-top:4px">＋ 参数</button>
        <div class="hint">发送时由 Go 服务生成全局唯一请求 ID，登记到本地收集器。</div>
      </div>`;
  }
  return `
    <div class="action-card kind-${kind}">
      <div class="ac-head">
        <span class="ac-kind ${kind}">${{ set: '赋值 SET', goto: '跳转 GOTO', request: '设备请求 REQUEST' }[kind]}</span>
        <span class="ac-order">#${ai + 1}</span>
        <span class="ac-spacer"></span>
        <button class="btn btn-xs" data-act="move-action" data-pi="${pi}" data-bi="${bi}" data-ai="${ai}" data-dir="-1" ${ai === 0 ? 'disabled' : ''} title="上移">↑</button>
        <button class="btn btn-xs" data-act="move-action" data-pi="${pi}" data-bi="${bi}" data-ai="${ai}" data-dir="1" ${ai === actionCount - 1 ? 'disabled' : ''} title="下移">↓</button>
        <button class="btn btn-xs btn-danger" data-act="del-action" data-pi="${pi}" data-bi="${bi}" data-ai="${ai}">删除</button>
      </div>
      <div class="ac-grid">${fields}</div>
    </div>`;
}

function actionAt(desc) {
  const [pi, bi, ai] = desc.split(':').map(Number);
  return state.editing.pages[pi].buttons[bi].actions[ai];
}

function setSetValue(a, text) {
  const t = String(text);
  if (t.trim() === '') {
    delete a.value; delete a.expr;
    return;
  }
  if (/^-?\d+$/.test(t.trim())) {
    a.value = Number(t.trim());
    delete a.expr;
  } else {
    a.expr = t;
    delete a.value;
  }
}

/* editor field events (mutate model only; no re-render while typing) */
function onFieldInput(e) {
  const el = e.target.closest('[data-edit],[data-params]');
  if (!el || state.tab !== 'editor') return;
  if (el.hasAttribute('data-params')) { rebuildParams(el); return; }
  applyEdit(el);
}

function onFieldChange(e) {
  const el = e.target;
  if (el.matches('[data-branch-select]')) {
    switchBranch(el.value);
    return;
  }
  if (el.matches('[data-auto-confirm]')) {
    state.autoConfirm = el.checked;
    return;
  }
  if (el.closest('[data-edit]') && state.tab === 'editor') applyEdit(el);
}

function applyEdit(el) {
  const d = el.dataset.edit;
  if (!d || !state.editing) return;
  const val = el.value;
  const E = state.editing;
  const parts = d.split(':');
  switch (parts[0]) {
    case 'flow-name': E.name = val; break;
    case 'flow-desc': E.description = val; break;
    case 'start-page': E.startPageId = val; break;
    case 'var-name': E.variables[+parts[1]].name = val; break;
    case 'var-id': E.variables[+parts[1]].id = val; break;
    case 'var-type':
      E.variables[+parts[1]].type = val;
      if (val === 'int' && typeof E.variables[+parts[1]].initial !== 'number') E.variables[+parts[1]].initial = 0;
      if (val === 'bool' && typeof E.variables[+parts[1]].initial !== 'boolean') E.variables[+parts[1]].initial = false;
      renderEditor();
      break;
    case 'var-init': E.variables[+parts[1]].initial = parseScalar(val); break;
    case 'var-init-bool': E.variables[+parts[1]].initial = val === 'true'; break;
    case 'page-title': E.pages[+parts[1]].title = val; break;
    case 'page-id': E.pages[+parts[1]].id = val; break;
    case 'page-body': E.pages[+parts[1]].body = val; break;
    case 'btn-label': E.pages[+parts[1]].buttons[+parts[2]].label = val; break;
    case 'btn-style': E.pages[+parts[1]].buttons[+parts[2]].style = val; break;
    case 'act-kind': {
      const a = actionAt(parts.slice(1).join(':'));
      a.kind = val;
      if (val === 'set' && !a.varId && E.variables[0]) a.varId = E.variables[0].id;
      if (val === 'goto' && !a.pageId && E.pages[0]) a.pageId = E.pages[0].id;
      if (val === 'request' && !a.command) a.command = 'device.scan';
      renderEditor();
      break;
    }
    case 'act-var': actionAt(parts.slice(1).join(':')).varId = val; break;
    case 'act-page': actionAt(parts.slice(1).join(':')).pageId = val; break;
    case 'act-cond': actionAt(parts.slice(1).join(':')).condition = val; break;
    case 'act-cmd': actionAt(parts.slice(1).join(':')).command = val; break;
    case 'act-detail': actionAt(parts.slice(1).join(':')).detail = val; break;
    case 'act-setvalue': setSetValue(actionAt(parts.slice(1).join(':')), val); break;
    case 'act-setbool': {
      const a = actionAt(parts.slice(1).join(':'));
      a.value = val === 'true';
      delete a.expr;
      break;
    }
  }
}

function rebuildParams(container) {
  const desc = container.dataset.params;
  const [pi, bi, ai] = desc.split(':').map(Number);
  const a = state.editing.pages[pi].buttons[bi].actions[ai];
  const params = {};
  $$('.param-row', container).forEach(row => {
    const k = $('.pk', row).value.trim();
    const v = $('.pv', row).value;
    if (k) params[k] = parseScalar(v);
  });
  a.params = Object.keys(params).length ? params : {};
}

/* ---------------- editor actions ---------------- */

async function editorNewFlow() {
  const tpl = {
    id: '', name: '未命名设备流程', description: '', startPageId: 'p_start', version: 1,
    variables: [{ id: 'x', name: 'x', type: 'int', initial: 0 }],
    pages: [{
      id: 'p_start', title: '开始页', body: '在这里描述本页内容，可用 {{x}} 显示变量。',
      buttons: [{ id: 'b1', label: '下一步', style: 'primary', actions: [] }],
    }],
  };
  try {
    const saved = await api('POST', '/api/flows', tpl);
    state.flows = (await api('GET', '/api/flows')).flows || [];
    state.editorFlowId = saved.id;
    state.editing = deepClone(saved);
    state.editorError = null;
    renderEditor();
    toast('已创建新流程，可在左侧切换', 'success');
  } catch (e) { toast('创建流程失败：' + e.message, 'error'); }
}

async function editorLoadDemo() {
  try {
    const f = await api('POST', '/api/flows/demo');
    state.flows = (await api('GET', '/api/flows')).flows || [];
    state.editorFlowId = f.id;
    state.editing = deepClone(f);
    state.editorError = null;
    renderEditor();
    toast('已载入示例流程「' + f.name + '」', 'success');
  } catch (e) { toast('载入示例失败：' + e.message, 'error'); }
}

function editorSelectFlow(id) {
  const f = state.flows.find(x => x.id === id);
  if (!f) return;
  state.editorFlowId = id;
  state.editing = deepClone(f);
  state.editorError = null;
  renderEditor();
}

async function editorSave(andPlay) {
  if (!state.editing) return;
  state.editorError = null;
  try {
    const payload = deepClone(state.editing);
    const saved = await api('PUT', '/api/flows/' + encodeURIComponent(state.editing.id), payload);
    state.editing = deepClone(saved);
    state.editorFlowId = saved.id;
    state.flows = (await api('GET', '/api/flows')).flows || [];
    renderEditor();
    toast(andPlay ? '已保存，正在创建播放…' : '流程已保存到 Go 服务', 'success');
    if (andPlay) {
      const view = await api('POST', '/api/sessions', { flowId: saved.id });
      state.current = view;
      state.selectedStepId = view.session.steps[0].id;
      state.inspTab = 'collector';
      state.collFilter = 'all';
      await refreshSessions();
      switchTab('player');
      renderPlayer();
      updateTopBadge();
    }
  } catch (e) {
    state.editorError = e.message;
    renderEditor();
    toast('保存被服务端拒绝：' + e.message, 'error');
  }
}

async function editorDelete() {
  if (!state.editing) return;
  if (!window.confirm('确定删除流程「' + state.editing.name + '」？已有播放会话保留其快照，不受影响。')) return;
  try {
    await api('DELETE', '/api/flows/' + encodeURIComponent(state.editing.id));
    state.flows = (await api('GET', '/api/flows')).flows || [];
    state.editing = null;
    state.editorFlowId = null;
    renderEditor();
    toast('流程已删除', 'success');
  } catch (e) { toast('删除失败：' + e.message, 'error'); }
}

function mutateEditor(fn) {
  fn(state.editing);
  renderEditor();
}

/* ================================================================
   PLAYER
   ================================================================ */

function renderPlayer() {
  updateTopBadge();
  const root = $('#player-root');
  if (!state.current) {
    root.innerHTML = `<div class="loading-box"><span class="spinner dark" style="width:22px;height:22px;border-width:3px"></span><div>正在加载播放会话…</div></div>`;
    return;
  }
  const view = state.current;
  root.innerHTML = `
    <aside class="pane">${leftPaneHTML(view)}</aside>
    <section class="stage-wrap" id="stage-wrap">${stageHTML(view)}</section>
    <aside class="pane">${rightPaneHTML(view)}</aside>`;
}

function leftPaneHTML(view) {
  const sess = view.session;
  return `
    <div class="session-bar">
      <div class="sb-title">🎬 ${esc(sess.name)}</div>
      <div class="sb-sub">${esc(shortId(sess.id))} · 流程 ${esc(sess.flowName)}</div>
      <select class="select branch-select" data-branch-select aria-label="切换分支">
        ${view.branches.map(b => `<option value="${esc(b.id)}" ${b.id === sess.activeBranchId ? 'selected' : ''}>
          ${esc(b.label)} · ${b.stepCount} 步${b.isMain ? '' : '（源自 #' + (view.session.steps.find(s => s.id === b.originStepId)?.seq || '?')}')}
        </option>`).join('')}
      </select>
      <div class="btn-row">
        <button class="btn btn-sm btn-primary" data-act="new-session" style="flex:1">＋ 新建播放</button>
        <button class="btn btn-sm" data-act="reopen-session" title="从服务端重新打开本次播放，不重新执行历史">↻ 重开</button>
      </div>
    </div>
    <div class="pane-head">
      <h2>时间线 / 步骤树</h2>
      <span class="spacer"></span>
      <span class="tag tag-neutral">${sess.steps.length} 步</span>
    </div>
    <div class="pane-scroll">
      <div class="timeline">${timelineHTML(view)}</div>
    </div>
    <div class="pane-foot hint">点击任一步可回到当时页面与变量（只读重建，不发请求）；在历史步上点击设备按钮即从该点分叉。</div>`;
}

function timelineHTML(view) {
  const sel = viewedStep(view);
  const reqMap = new Map(view.requests.map(r => [r.id, r]));
  return view.session.steps.map(st => {
    const selected = sel && sel.id === st.id;
    const bc = branchClass(view, st);
    const fork = isBranchFirst(view, st);
    const pageLabel = st.kind === 'root'
      ? '起始页：' + pageTitle(view, st.pageAfterId)
      : pageTitle(view, st.pageBeforeId) + ' → ' + pageTitle(view, st.pageAfterId);
    const reqTags = (st.requests || []).map(rt => {
      const r = reqMap.get(rt.requestId);
      const status = r ? r.status : 'pending';
      const cls = status === 'confirmed' ? 'tag-confirmed' : status === 'rejected' ? 'tag-rejected' : 'tag-pending';
      const txt = status === 'confirmed' ? '请求已确认' : status === 'rejected' ? '请求已驳回' : '请求待确认';
      return `<span class="tag ${cls}">⚡ ${esc(rt.command)} · ${txt}</span>`;
    }).join('');
    const branchTag = st.branchId === 'main'
      ? '<span class="tag tag-main">主线</span>'
      : `<span class="tag tag-branch">${esc(view.branches.find(b => b.id === st.branchId)?.label || '分支')}</span>`;
    return `
      <button class="tl-item ${selected ? 'selected' : ''} ${st.kind === 'root' ? 'is-root' : ''} ${bc} ${fork ? 'fork' : ''}"
              data-act="select-step" data-step="${esc(st.id)}"
              title="${esc('查看第 ' + st.seq + ' 步当时状态')}">
        <span class="tl-connector"></span>
        <span class="tl-dot">${st.kind === 'root' ? '●' : '▶'}</span>
        <span class="tl-seq">${st.seq === 1 && st.kind === 'root' ? '初始状态' : '#' + st.seq} · ${fmtTime(st.createdAt)}</span>
        <span class="tl-label">${st.kind === 'root' ? '进入「' + esc(pageTitle(view, st.pageAfterId)) + '」' : esc(st.buttonLabel || '按钮')}</span>
        <span class="tl-page">${esc(pageLabel)}</span>
        <span class="tl-tags">${branchTag}${reqTags}</span>
      </button>`;
  }).join('');
}

function stageHTML(view) {
  const st = viewedStep(view);
  const head = activeHead(view);
  const reviewing = !!(st && head && st.id !== head.id);
  const page = pageOf(view, st.pageAfterId);
  const vars = st.varsAfter || {};
  const now = new Date();
  const clock = now.toLocaleTimeString('zh-CN', { hour12: false, hour: '2-digit', minute: '2-digit' });

  return `
    ${reviewing ? `
      <div class="review-banner">
        <span class="rb-ico">⏪</span>
        <div class="rb-text">
          <b>回顾模式 · 第 #${st.seq} 步</b><br/>
          正在重建「${esc(pageTitle(view, st.pageAfterId))}」当时的页面与变量；回退查看<b>不会再次发送请求</b>。
          在下方设备点击按钮将<b>从这一步创建新分支</b>，旧分支未来保持不变。
        </div>
        <button class="btn btn-sm" data-act="goto-head">回到最新</button>
      </div>` : ''}

    <div class="device">
      <div class="device-screen">
        <div class="device-statusbar">
          <span>${clock}</span>
          <span class="ds-icons"><span>📶</span><span>🔋</span></span>
        </div>
        <div class="device-appbar">
          <div class="da-kicker">Device Setup · Prototype</div>
          <h2>${esc(page ? page.title : st.pageAfterId)}</h2>
          <div class="da-pageid">page: ${esc(st.pageAfterId)}${reviewing ? ' · historical snapshot' : ''}</div>
        </div>
        <div class="device-body">
          <div class="db-text">${formatBody(page ? page.body : '', vars)}</div>
          <div class="var-strip">
            ${view.session.flow.variables.map(v => {
              const val = vars[v.id];
              return `<span class="var-chip v-${v.type}">
                <span class="vc-name">${esc(v.name)}</span>
                <span class="vc-val">${esc(fmtVal(val))}</span>
                <span class="tag tag-${v.type === 'int' ? 'int' : 'bool'}" style="padding:0 6px">${v.type}</span>
              </span>`;
            }).join('')}
          </div>
        </div>
        <div class="device-actions">
          ${page && page.buttons.length ? page.buttons.map(b => `
            <button class="device-btn ${esc(b.style || 'primary')}" data-act="device-button" data-btn="${esc(b.id)}"
                    ${state.busy ? 'disabled' : ''}>
              ${state.busy && state.busyButtonId === b.id ? '<span class="spinner"></span>' : ''}
              ${esc(b.label)}
            </button>`).join('')
            : '<div class="empty-hint">此页面没有按钮。可在左侧时间线选择其他步骤。</div>'}
        </div>
      </div>
    </div>

    <div class="step-detail-card">
      <div class="sdc-head">🔎 第 #${st.seq} 步执行记录
        <span class="spacer" style="flex:1"></span>
        <span class="tag tag-neutral">${st.kind === 'root' ? '初始' : esc(st.buttonLabel || '')}</span>
      </div>
      <div class="sdc-body">${traceHTML(view, st)}</div>
    </div>`;
}

function traceHTML(view, st) {
  const blocks = [];
  if (st.kind === 'root') {
    blocks.push(`<div class="trace-block"><div class="tb-title">初始状态</div>
      <div class="trace-row"><div class="tr-main">变量取流程定义的初始值，页面为起始页 <code>${esc(st.pageAfterId)}</code>。此步骤不产生请求。</div></div></div>`);
  }
  if (st.conditions && st.conditions.length) {
    blocks.push(`<div class="trace-block">
      <div class="tb-title">🧭 条件判定 · 统一使用本步动作前快照</div>
      ${st.conditions.map(tr => `
        <div class="trace-row">
          <div class="tr-main">
            <span class="trace-expr">${tr.expr === '' ? '（无条件跳转）' : esc(tr.expr)}</span>
            <div class="hint" style="margin-top:3px">snapshot ${esc(snapSummary(tr.snapshot))} · 结果 <b>${tr.result}</b></div>
          </div>
          <span class="verdict ${tr.matched ? 'hit' : 'miss'}">${tr.matched ? '命中 → ' + esc(st.pageAfterId) : (tr.result ? '为真但未选中' : '不满足')}</span>
        </div>`).join('')}
    </div>`);
  }
  if (st.assignments && st.assignments.length) {
    blocks.push(`<div class="trace-block">
      <div class="tb-title">✍️ 赋值顺序 · 按声明顺序执行</div>
      ${st.assignments.map((a, i) => `
        <div class="trace-row">
          <span class="tl-seq">#${i + 1}</span>
          <div class="tr-main">
            <b>${esc(a.varName)}</b> <span class="mono hint">${esc(a.varId)}</span>
            ${a.expression ? `<span class="trace-expr" style="margin-left:6px">${esc(a.expression)}</span>` : '<span class="hint">字面量</span>'}
            <div style="margin-top:2px"><span class="trace-before">${esc(fmtVal(a.before))}</span>
              <span class="trace-arrow"> → </span><span class="trace-after">${esc(fmtVal(a.after))}</span></div>
          </div>
        </div>`).join('')}
    </div>`);
  }
  if (st.requests && st.requests.length) {
    const reqMap = new Map(view.requests.map(r => [r.id, r]));
    blocks.push(`<div class="trace-block">
      <div class="tb-title">📡 模拟设备请求 · 唯一 ID 已登记收集器</div>
      ${st.requests.map(rt => {
        const r = reqMap.get(rt.requestId);
        const status = r ? r.status : 'pending';
        const cls = status === 'confirmed' ? 'tag-confirmed' : status === 'rejected' ? 'tag-rejected' : 'tag-pending';
        return `<div class="trace-row">
          <div class="tr-main">
            <span class="req-cmd">${esc(rt.command)}</span>
            <div class="req-id">${esc(rt.requestId)} <button class="copy-btn" data-act="copy-id" data-id="${esc(rt.requestId)}">复制</button></div>
          </div>
          <span class="tag ${cls}">${status === 'confirmed' ? '已确认' : status === 'rejected' ? '已驳回' : '待确认'}</span>
          <button class="btn btn-xs" data-act="goto-collector">收集器</button>
        </div>`;
      }).join('')}
    </div>`);
  }
  if (blocks.length === 0) {
    blocks.push(`<div class="hint" style="padding:4px 2px">本步没有条件、赋值或请求（纯停留/查看）。</div>`);
  }
  return blocks.join('');
}

function rightPaneHTML(view) {
  const pending = view.requests.filter(r => r.status === 'pending').length;
  const tabs = [
    ['vars', '变量快照', 0],
    ['trace', '步骤轨迹', 0],
    ['collector', '请求收集器', pending],
  ];
  return `
    <div class="inspector-tabs">
      ${tabs.map(([id, label, count]) => `
        <button class="inspector-tab ${state.inspTab === id ? 'active' : ''}" data-act="inspector-tab" data-itab="${id}">
          ${label}${count > 0 ? `<span class="tab-count">${count}</span>` : ''}
        </button>`).join('')}
    </div>
    <div class="insp-body" id="insp-body">${inspectorBodyHTML(view)}</div>`;
}

function inspectorBodyHTML(view) {
  if (state.inspTab === 'vars') return varsTabHTML(view);
  if (state.inspTab === 'trace') {
    const st = viewedStep(view);
    return `<div class="hint">当前查看：第 #${st.seq} 步（${st.kind === 'root' ? '初始状态' : esc(st.buttonLabel || '')}）</div>${traceHTML(view, st)}`;
  }
  return collectorTabHTML(view);
}

function varsTabHTML(view) {
  const st = viewedStep(view);
  const vars = st.varsAfter || {};
  return `
    <div class="hint">以下是时间线中<b>当前选中步骤</b>完成后的变量快照。切换时间线步骤即可查看当时的值。</div>
    ${view.session.flow.variables.map(v => `
      <div class="var-inspect-row ${v.type}">
        <div>
          <div class="vi-name">${esc(v.name)}</div>
          <div class="vi-id">${esc(v.id)} · 初始 ${esc(fmtVal(v.initial))}</div>
        </div>
        <span class="vi-val">${esc(fmtVal(vars[v.id]))}</span>
        <span class="tag tag-${v.type === 'int' ? 'int' : 'bool'}">${v.type}</span>
      </div>`).join('')}
    ${view.session.flow.variables.length === 0 ? '<div class="empty-hint">该流程没有定义变量。</div>' : ''}`;
}

function collectorTabHTML(view) {
  const reqs = view.requests;
  const counts = {
    all: reqs.length,
    pending: reqs.filter(r => r.status === 'pending').length,
    confirmed: reqs.filter(r => r.status === 'confirmed').length,
    rejected: reqs.filter(r => r.status === 'rejected').length,
  };
  const filtered = state.collFilter === 'all' ? reqs : reqs.filter(r => r.status === state.collFilter);
  const stepSeq = new Map(view.session.steps.map(s => [s.id, s.seq]));

  return `
    <div class="collector-note">
      本地请求收集器：每个模拟设备请求都有<b>唯一 ID</b>。回退/重开只重建页面与变量，<b>不会重发</b>已登记请求；
      「待确认」请求单独列出，确认前不会被当作完成。
    </div>
    <div class="collector-tools">
      <label class="switch-row">
        <input type="checkbox" data-auto-confirm ${state.autoConfirm ? 'checked' : ''} />
        <span class="switch"></span>演示自动应答
      </label>
      <span style="flex:1"></span>
      <button class="btn btn-sm btn-primary" data-act="confirm-all" ${counts.pending === 0 ? 'disabled' : ''}>全部确认（${counts.pending}）</button>
    </div>
    <div class="filter-chips">
      ${[['all', '全部'], ['pending', '待确认'], ['confirmed', '已确认'], ['rejected', '已驳回']].map(([k, label]) => `
        <button class="filter-chip ${state.collFilter === k ? 'active' : ''}" data-act="collector-filter" data-f="${k}">${label} ${counts[k]}</button>`).join('')}
    </div>
    ${filtered.length === 0 ? `<div class="empty-hint">${state.collFilter === 'pending' ? '没有待确认请求 —— 所有请求都已有设备应答。' : '收集器中没有请求。点击设备按钮中的请求动作即可发出模拟请求。'}</div>`
      : filtered.map(r => `
        <div class="req-card status-${r.status}">
          <div class="req-top">
            <span class="req-cmd">${esc(r.command)}</span>
            <span class="spacer" style="flex:1"></span>
            <span class="tag tag-${r.status}">${r.status === 'pending' ? '待确认' : r.status === 'confirmed' ? '已确认' : '已驳回'}</span>
          </div>
          <div class="req-id">ID: ${esc(r.id)}
            <button class="copy-btn" data-act="copy-id" data-id="${esc(r.id)}">复制</button>
          </div>
          ${r.detail ? `<div class="req-detail">${esc(r.detail)}</div>` : ''}
          ${r.params && Object.keys(r.params).length ? `<div class="req-params">${esc(JSON.stringify(r.params))}</div>` : ''}
          <div class="req-meta">
            <span>步骤 #${stepSeq.get(r.stepId) || '?'}</span>
            <span>${esc(r.branchId === 'main' ? '主线' : '分支')}</span>
            <span>${fmtTime(r.createdAt)} 发出</span>
            ${r.confirmedAt ? `<span>· ${fmtTime(r.confirmedAt)} 确认</span>` : ''}
          </div>
          ${r.status === 'pending' ? `
            <div class="req-actions">
              <button class="btn btn-sm btn-primary" data-act="confirm-req" data-id="${esc(r.id)}">✓ 模拟设备确认</button>
              <button class="btn btn-sm" data-act="reject-req" data-id="${esc(r.id)}">驳回</button>
            </div>` : (r.confirmNote ? `<div class="hint">应答备注：${esc(r.confirmNote)}</div>` : '')}
        </div>`).join('')}`;
}

/* ---------------- player actions ---------------- */

async function onDeviceButton(buttonId) {
  if (state.busy || !state.current) return;
  const view = state.current;
  const st = viewedStep(view);
  state.busy = true;
  state.busyButtonId = buttonId;
  renderPlayer();
  try {
    const nonce = (window.crypto && crypto.randomUUID) ? crypto.randomUUID() : uid('nonce');
    const res = await api('POST', `/api/sessions/${view.session.id}/play`, {
      buttonId,
      fromStepId: st ? st.id : null,
      nonce,
    });
    state.current = res.view;
    state.selectedStepId = res.step.id;
    state.inspTab = 'trace';
    await refreshSessions();
    renderPlayer();
    updateTopBadge();
    const reqCount = (res.createdRequests || []).length;
    toast(`已执行「${res.step.buttonLabel}」→ ${pageTitle(res.view, res.step.pageAfterId)}${reqCount ? `，发出 ${reqCount} 条模拟请求` : ''}`, 'success');
    if (state.autoConfirm && res.createdRequests && res.createdRequests.length) {
      scheduleAutoConfirm(res.createdRequests);
    }
  } catch (e) {
    toast('操作失败：' + e.message, 'error');
    renderPlayer();
  } finally {
    state.busy = false;
    state.busyButtonId = null;
    renderPlayer();
  }
}

function scheduleAutoConfirm(reqs) {
  reqs.forEach((r, i) => {
    setTimeout(async () => {
      try {
        await api('POST', `/api/collector/requests/${encodeURIComponent(r.id)}/confirm`, { note: '演示自动应答' });
        if (state.current) await refreshCurrent();
      } catch (_) { /* may already be handled */ }
    }, 1400 + i * 800);
  });
}

async function switchBranch(branchId) {
  if (!state.current) return;
  try {
    const view = await api('POST', `/api/sessions/${state.current.session.id}/branch`, { branchId });
    state.current = view;
    const b = view.branches.find(x => x.id === branchId);
    state.selectedStepId = b ? b.headStepId : null;
    renderPlayer();
    toast(`已切换到「${b ? b.label : branchId}」最新状态`, 'success');
  } catch (e) { toast('切换分支失败：' + e.message, 'error'); }
}

async function newSessionFromCurrentFlow() {
  const flowId = state.current ? state.current.session.flowId : DEMO_FLOW_ID;
  try {
    const view = await api('POST', '/api/sessions', { flowId });
    state.current = view;
    state.selectedStepId = view.session.steps[0].id;
    state.inspTab = 'collector';
    state.collFilter = 'all';
    await refreshSessions();
    renderPlayer();
    updateTopBadge();
    toast('已新建播放（使用服务端最新保存的流程定义）', 'success');
  } catch (e) { toast('新建播放失败：' + e.message, 'error'); }
}

async function reopenSession() {
  if (!state.current) return;
  await refreshCurrent();
  const head = activeHead(state.current);
  state.selectedStepId = head ? head.id : state.selectedStepId;
  renderPlayer();
  toast('已重新打开本次播放：历史步骤与请求按记录恢复，未重复发送', 'success');
}

async function setRequestStatus(id, status) {
  try {
    await api('POST', `/api/collector/requests/${encodeURIComponent(id)}/${status}`, {
      note: status === 'confirm' ? '界面操作：模拟设备确认' : '界面操作：模拟设备驳回',
    });
    toast(status === 'confirm' ? '请求已确认（收集器记录为已完成）' : '请求已驳回', 'success');
    await refreshCurrent();
  } catch (e) { toast('更新请求状态失败：' + e.message, 'error'); }
}

async function confirmAllPending() {
  if (!state.current) return;
  const pending = state.current.requests.filter(r => r.status === 'pending');
  for (const r of pending) {
    try { await api('POST', `/api/collector/requests/${encodeURIComponent(r.id)}/confirm`, { note: '全部确认' }); } catch (_) {}
  }
  await refreshCurrent();
  toast(`已确认 ${pending.length} 条待处理请求`, 'success');
}

/* ---------------- global click dispatch ---------------- */

async function onClick(e) {
  const tabBtn = e.target.closest('[data-tab]');
  if (tabBtn && !tabBtn.hasAttribute('data-act')) {
    switchTab(tabBtn.dataset.tab);
    return;
  }
  const el = e.target.closest('[data-act]');
  if (!el) return;
  const act = el.dataset.act;

  try {
    switch (act) {
      /* top nav */
      case 'jump-collector':
        switchTab('player');
        state.inspTab = 'collector';
        renderPlayer();
        break;
      case 'inspector-tab':
        state.inspTab = el.dataset.itab;
        renderPlayer();
        break;

      /* editor */
      case 'new-flow': await editorNewFlow(); break;
      case 'load-demo': await editorLoadDemo(); break;
      case 'select-flow': editorSelectFlow(el.dataset.id); break;
      case 'save-flow': await editorSave(false); break;
      case 'save-play': await editorSave(true); break;
      case 'reload-editor': {
        if (!state.editorFlowId) break;
        const f = await api('GET', '/api/flows/' + encodeURIComponent(state.editorFlowId));
        state.editing = deepClone(f); state.editorError = null; renderEditor();
        toast('已重读服务端保存的流程', 'success');
        break;
      }
      case 'delete-flow': await editorDelete(); break;
      case 'add-var':
        mutateEditor(E => {
          const n = E.variables.length + 1;
          E.variables.push({ id: 'v' + Date.now().toString(36).slice(-4), name: '新变量' + n, type: 'int', initial: 0 });
        });
        break;
      case 'del-var':
        mutateEditor(E => { E.variables.splice(+el.dataset.i, 1); });
        break;
      case 'add-page':
        mutateEditor(E => {
          const id = 'page_' + Date.now().toString(36).slice(-4);
          E.pages.push({ id, title: '新页面', body: '', buttons: [] });
          if (!E.startPageId) E.startPageId = id;
        });
        break;
      case 'del-page': {
        const pi = +el.dataset.pi;
        mutateEditor(E => {
          const removed = E.pages[pi];
          E.pages.splice(pi, 1);
          if (E.startPageId === removed.id) E.startPageId = E.pages[0] ? E.pages[0].id : '';
        });
        break;
      }
      case 'move-page': {
        const pi = +el.dataset.pi, dir = +el.dataset.dir, j = pi + dir;
        mutateEditor(E => {
          if (j < 0 || j >= E.pages.length) return;
          [E.pages[pi], E.pages[j]] = [E.pages[j], E.pages[pi]];
        });
        break;
      }
      case 'add-button': {
        const pi = +el.dataset.pi;
        mutateEditor(E => {
          E.pages[pi].buttons.push({ id: uid('b'), label: '新按钮', style: 'primary', actions: [] });
        });
        break;
      }
      case 'del-button':
        mutateEditor(E => { E.pages[+el.dataset.pi].buttons.splice(+el.dataset.bi, 1); });
        break;
      case 'add-action': {
        const pi = +el.dataset.pi, bi = +el.dataset.bi, kind = el.dataset.kind;
        mutateEditor(E => {
          const btn = E.pages[pi].buttons[bi];
          const base = { id: uid('a') };
          if (kind === 'set') {
            const v = E.variables[0];
            btn.actions.push({ ...base, kind: 'set', varId: v ? v.id : '', value: v && v.type === 'bool' ? false : 0 });
          } else if (kind === 'goto') {
            btn.actions.push({ ...base, kind: 'goto', pageId: E.pages[0] ? E.pages[0].id : '', condition: '' });
          } else {
            btn.actions.push({ ...base, kind: 'request', command: 'device.scan', detail: '', params: {} });
          }
        });
        break;
      }
      case 'del-action':
        mutateEditor(E => { E.pages[+el.dataset.pi].buttons[+el.dataset.bi].actions.splice(+el.dataset.ai, 1); });
        break;
      case 'move-action': {
        const pi = +el.dataset.pi, bi = +el.dataset.bi, ai = +el.dataset.ai, dir = +el.dataset.dir;
        mutateEditor(E => {
          const acts = E.pages[pi].buttons[bi].actions;
          const j = ai + dir;
          if (j < 0 || j >= acts.length) return;
          [acts[ai], acts[j]] = [acts[j], acts[ai]];
        });
        break;
      }
      case 'add-param': {
        const container = document.querySelector(`[data-params="${el.dataset.pi}:${el.dataset.bi}:${el.dataset.ai}"]`);
        if (container) {
          const row = document.createElement('div');
          row.className = 'param-row';
          row.innerHTML = `<input class="input input-mono pk" placeholder="参数名" value="" />
            <input class="input input-mono pv" placeholder="值" value="" />
            <button class="icon-btn" data-act="del-param" data-pi="${el.dataset.pi}" data-bi="${el.dataset.bi}" data-ai="${el.dataset.ai}" data-idx="999">✕</button>`;
          container.appendChild(row);
        }
        break;
      }
      case 'del-param': {
        const container = document.querySelector(`[data-params="${el.dataset.pi}:${el.dataset.bi}:${el.dataset.ai}"]`);
        const row = el.closest('.param-row');
        if (row) row.remove();
        if (container) rebuildParams(container);
        break;
      }

      /* player */
      case 'select-step':
        state.selectedStepId = el.dataset.step;
        renderPlayer();
        break;
      case 'goto-head': {
        const h = activeHead(state.current);
        state.selectedStepId = h ? h.id : null;
        renderPlayer();
        break;
      }
      case 'device-button':
        await onDeviceButton(el.dataset.btn);
        break;
      case 'new-session':
        await newSessionFromCurrentFlow();
        break;
      case 'reopen-session':
        await reopenSession();
        break;
      case 'collector-filter':
        state.collFilter = el.dataset.f;
        renderPlayer();
        break;
      case 'confirm-req':
        await setRequestStatus(el.dataset.id, 'confirm');
        break;
      case 'reject-req':
        await setRequestStatus(el.dataset.id, 'reject');
        break;
      case 'confirm-all':
        await confirmAllPending();
        break;
      case 'copy-id':
        await copyText(el.dataset.id);
        break;
      case 'goto-collector':
        state.inspTab = 'collector';
        renderPlayer();
        break;
      default:
        break;
    }
  } catch (e) {
    toast('操作出错：' + e.message, 'error');
  }
}

init();
