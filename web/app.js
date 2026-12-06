/* 安装向导前端：原生 JS，无框架、无外部资源。
 * 所有文件操作都由 Go 后端 /internal/wiz 执行；本文件只负责展示与发令。
 */
'use strict';

const $ = (sel) => document.querySelector(sel);
const $$ = (sel) => Array.from(document.querySelectorAll(sel));

const KIND_META = {
  'mkdir':       { cls: 'mkdir',      label: '新建目录' },
  'backup':      { cls: 'backup',     label: '备份' },
  'overwrite':   { cls: 'overwrite',  label: '覆盖旧文件' },
  'write-new':   { cls: 'new',        label: '新建文件' },
  'config':      { cls: 'config',     label: '生成配置' },
  'failpoint':   { cls: 'failpoint',  label: '可控失败点' },
};
const STATUS_META = {
  pending:         { cls: 'pending',     label: '等待' },
  running:         { cls: 'running',     label: '执行中' },
  done:            { cls: 'done',        label: '已完成' },
  failed:          { cls: 'failed',      label: '失败' },
  rolledback:      { cls: 'rolledback',  label: '已回滚' },
  conflict:        { cls: 'conflict',    label: '冲突' },
  skipped:         { cls: 'replayed',    label: '已跳过' },
  interrupted:     { cls: 'interrupted',label: '已中断' },
};
const RUN_STATUS_LABEL = {
  idle: '空闲', running: '安装中', completed: '安装完成',
  'rolled-back': '已反序回滚', 'rollback-conflict': '回滚完成但有冲突',
  interrupted: '进程中断（可恢复）',
};

let S = null;            // /api/state
let preview = null;      // {plan, disk, package}
let activeRunId = null;  // run whose steps are shown in progress
let journalTimer = null;
let pollTimer = null;

/* ---------------- helpers ---------------- */

function esc(s) {
  return String(s == null ? '' : s).replace(/[&<>"']/g, (c) => (
    { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]
  ));
}
function shortSHA(s) { return s ? s.slice(0, 12) + '…' : ''; }
function fmtBytes(n) {
  if (n == null) return '—';
  const u = ['B', 'KB', 'MB', 'GB']; let v = Number(n), i = 0;
  while (v >= 1024 && i < u.length - 1) { v /= 1024; i++; }
  return (i === 0 ? v : v.toFixed(1)) + ' ' + u[i];
}
function toast(msg, ms = 2600) {
  let t = $('.toast');
  if (!t) { t = document.createElement('div'); t.className = 'toast'; document.body.appendChild(t); }
  t.textContent = msg; t.classList.add('show');
  clearTimeout(t._h); t._h = setTimeout(() => t.classList.remove('show'), ms);
}
async function api(path, opts = {}) {
  const res = await fetch(path, {
    headers: { 'Content-Type': 'application/json' },
    ...opts,
    body: opts.body ? JSON.stringify(opts.body) : undefined,
  });
  let data = null;
  try { data = await res.json(); } catch { /* non-json */ }
  if (!res.ok || (data && data.ok === false)) {
    throw new Error((data && data.error) || ('HTTP ' + res.status));
  }
  return data;
}
function sleep(ms) { return new Promise((r) => setTimeout(r, ms)); }

function currentRun() {
  if (!S) return null;
  if (S.current && S.current.status === 'running') return S.current;
  if (S.current) return S.current;
  return S.recovered || null;
}
function displayRun() {
  // Progress view prefers the live/current run; recovery tab uses recovered too.
  return S ? (S.current || S.recovered) : null;
}

/* ---------------- tabs ---------------- */

$$('.tab').forEach((btn) => btn.addEventListener('click', () => {
  $$('.tab').forEach((b) => b.classList.toggle('active', b === btn));
  const name = btn.dataset.tab;
  $$('.panel').forEach((p) => p.classList.toggle('active', p.id === 'tab-' + name));
  if (name === 'journal') refreshJournal();
  if (name === 'recovery') renderRecovery();
}));

/* ---------------- data loading ---------------- */

async function refreshState() {
  try {
    const d = await api('/api/state');
    S = d.state;
    renderAll();
  } catch (e) {
    $('#connDot').className = 'dot err';
    $('#rootLabel').textContent = '与 Go 服务断开：' + e.message;
  }
}

async function loadPreview() {
  const scenario = $('#scenarioSelect').value;
  try {
    if (scenario === 'package') {
      const d = await api('/api/package');
      preview = { plan: d.plan, disk: d.disk, pkg: d.package };
    } else {
      const d = await api('/api/preview-scenario?scenario=' + encodeURIComponent(scenario));
      preview = { plan: d.plan, disk: d.disk, pkg: S && S.package };
    }
    renderPlan();
    populateStepSelects();
  } catch (e) {
    toast('计划加载失败: ' + e.message);
  }
}

function connectSSE() {
  try {
    const es = new EventSource('/api/events');
    es.onmessage = (ev) => {
      try {
        const msg = JSON.parse(ev.data);
        if (msg.type === 'state' && msg.state) { S = msg.state; renderAll(); }
        if (msg.type === 'event' && msg.event) appendLiveLog(msg.event);
      } catch { /* ignore */ }
    };
    es.onerror = () => { /* polling fallback continues */ };
  } catch { /* EventSource unavailable -> polling */ }
}

/* ---------------- render: header / package / disk ---------------- */

function renderAll() {
  renderHeader();
  renderProgress();
  renderRecovery();
}

function renderHeader() {
  if (!S) return;
  $('#connDot').className = 'dot ok';
  $('#rootLabel').textContent = S.root;
  $('#rootHint2').textContent = S.root + '/target';
  $('#footerTime').textContent = '本地时间 ' + new Date().toLocaleString();

  const pkg = S.package;
  const pill = $('#pkgPill');
  if (!pkg) { pill.textContent = '材料包未加载'; return; }
  const bad = pkg.entries.filter((e) => !e.ok);
  if (pkg.allVerified && bad.length === 0) {
    pill.innerHTML = `材料包 ${esc(pkg.entries.length)} 个文件 sha256 全部校验通过`;
    pill.style.color = '#bbf7d0';
  } else {
    pill.innerHTML = `材料包校验失败 ${bad.length} 项`;
    pill.style.color = '#fecaca';
  }
  renderPackageInfo(pkg);
}

function renderPackageInfo(pkg) {
  const el = $('#packageInfo');
  if (!pkg) { el.textContent = '未配置材料包'; return; }
  el.innerHTML =
    `<div>清单：<code>${esc(pkg.manifestPath)}</code></div>` +
    pkg.entries.map((e) => `
      <div class="pkg-entry">
        <div>
          <div><b>${esc(e.path)}</b> → 安装为 <code>${esc(e.installRel)}</code></div>
          <div class="hash">sha256 ${esc(e.actualSha || e.sha256)} · ${fmtBytes(e.size)}</div>
        </div>
        <div>${e.ok ? '<span class="ok-text">✓ 校验通过</span>' : '<span class="err-text">✗ ' + esc(e.error || '校验失败') + '</span>'}</div>
      </div>`).join('');
}

function renderDisk() {
  const el = $('#diskCard');
  const d = preview && preview.disk;
  if (!d) { el.innerHTML = '<span class="muted">—</span>'; return; }
  const enough = d.sufficient;
  el.innerHTML = `
    <div class="disk-grid">
      <div class="disk-item"><div class="k">磁盘可用</div><div class="v">${esc(d.availableHuman)}</div></div>
      <div class="disk-item"><div class="k">安装文件 / 生成配置</div><div class="v">${fmtBytes(d.installBytes)}</div></div>
      <div class="disk-item"><div class="k">覆盖前备份（计入需求）</div><div class="v">${fmtBytes(d.backupBytes)}</div></div>
      <div class="disk-item"><div class="k">日志 / 状态预留</div><div class="v">${fmtBytes(d.journalReserveBytes)}</div></div>
      <div class="disk-item disk-total">
        <div class="k">合计需求</div>
        <div class="v ${enough ? '' : 'disk-warn'}">${esc(d.needHuman)} ${enough ? '· 空间充足' : '· 空间不足'}</div>
      </div>
    </div>`;
}

/* ---------------- render: plan ---------------- */

const SCENARIO_HINTS = {
  package: '计划来自 materials/manifest.json：清单文件先做 sha256 校验；按目标当前状态区分新建 / 覆盖 / 生成配置。种子演示状态下 cases.json 为旧版本（覆盖），config/ 为已存在目录（保留）。',
  normal: '等价映射 materials/cases.json 的 normal：先 backup:cfg（真实复制 cfg=old 并记录权限/哈希），再 write:cfg=new（覆盖并自带备份），最后 fail 可控失败点。引擎自动反序回滚。',
  counterexample: '等价映射 counterexample：安装器真实写入 newfile=v1；你用“模拟其他程序改写”把它改成 v2；点取消后回滚检测到当前字节既非 v1 也无原始备份可压，于是保留 v2 并报告冲突。',
  recovery: '等价映射 recovery 的 journal=step2-complete / restart：运行到 step2 后中断（可用真实崩溃或页内重启引擎），重新启动后重放日志，step1/step2 不重复执行、不重复覆盖，可继续或回滚。',
};

function renderPlan() {
  renderDisk();
  const sel = $('#scenarioSelect').value;
  $('#scenarioHint').textContent = SCENARIO_HINTS[sel] || '';
  const list = $('#planList');
  if (!preview || !preview.plan) { list.innerHTML = '<div class="empty">无计划</div>'; return; }
  list.innerHTML = preview.plan.steps.map((st, i) => planStepRow(st, i, false)).join('');
  bindCompareButtons(list);
}

function kindBadge(kind) {
  const m = KIND_META[kind] || { cls: 'pending', label: kind };
  return `<span class="badge ${m.cls}">${esc(m.label)}</span>`;
}
function statusBadge(status) {
  const m = STATUS_META[status] || { cls: 'pending', label: status || '—' };
  return `<span class="badge ${m.cls}">${esc(m.label)}</span>`;
}

function planStepRow(st, i, live) {
  const tags = [kindBadge(st.kind)];
  if (live && st.status) tags.push(statusBadge(st.status));
  if (live && st.replayed) tags.push('<span class="badge replayed">日志恢复·未重跑</span>');
  if (live && st.rollback) {
    const rbLabel = {
      restored: '已恢复原字节+权限', removed: '已删除新建文件/目录',
      'kept-conflict': '冲突保留', 'skipped-preexisting': '原目录保留',
      'backup-removed': '备份清理', 'already-original': '已是原始字节',
      'removed-missing': '目标本已缺失',
    }[st.rollback] || st.rollback;
    tags.push(`<span class="badge rolledback">${esc(rbLabel)}</span>`);
  }
  const path = st.relPath ? `<div class="step-path">${esc(st.relPath)}${st.preExists ? ' · 已存在' : ''}${st.preMode ? ' · 权限 ' + modeOctal(st.preMode) : ''}</div>` : '';
  const msg = st.message ? `<div class="step-msg ${st.conflict ? 'conflict-msg' : ''}">${esc(st.message)}</div>` : '';
  const conflict = st.conflict ? `<div class="step-msg conflict-msg">⚠ 冲突：${esc(st.conflict.detail || st.conflict.reason)}（当前 ${shortSHA(st.conflict.currentSha256)}，已保留）</div>` : '';
  const compare = (st.relPath || st.kind === 'backup') ? `<div class="step-actions"><button class="link-btn" data-compare="${esc(st.id)}">文件对照视图</button></div>` : '';
  const cls = live ? ('step ' + stepRowClass(st)) : 'step';
  const num = live && st.status === 'done' ? '✓' : live && st.status === 'failed' ? '✕' : (i + 1);
  return `<div class="${cls}" data-step-id="${esc(st.id)}">
    <div class="step-num">${num}</div>
    <div class="step-main">
      <div class="step-title">${esc(st.title)}</div>
      ${path}${msg}${conflict}${compare}
    </div>
    <div class="step-tags">${tags.join('')}</div>
  </div>`;
}
function modeOctal(m) { return '0' + (m & 0o777).toString(8); }
function stepRowClass(st) {
  if (st.conflict || st.rollback === 'kept-conflict') return 'conflict';
  if (st.status === 'failed') return 'failed';
  if (st.status === 'running') return 'running';
  if (st.rollback) return 'rolledback';
  if (st.status === 'done') return 'done';
  return '';
}

function populateStepSelects() {
  const steps = preview && preview.plan ? preview.plan.steps : [];
  const opts = steps.map((s) => `<option value="${esc(s.id)}">${esc(s.id)} · ${esc(s.title.slice(0, 28))}</option>`).join('');
  for (const id of ['failStepSelect', 'crashStepSelect', 'extStepSelect']) {
    const sel = $('#' + id);
    const cur = sel.value;
    const placeholder = id === 'failStepSelect' ? '<option value="">（不注入）</option>'
      : id === 'crashStepSelect' ? '<option value="">（不崩溃）</option>'
      : '<option value="">（选择文件步骤）</option>';
    sel.innerHTML = placeholder + opts;
    if (cur && steps.some((s) => s.id === cur)) sel.value = cur;
  }
  // External modify only makes sense for file-producing steps.
  const ext = $('#extStepSelect');
  Array.from(ext.options).forEach((o) => {
    const st = steps.find((x) => x.id === o.value);
    if (st && ['mkdir', 'failpoint', 'backup'].includes(st.kind)) o.disabled = true;
  });
}

/* ---------------- render: progress ---------------- */

function renderProgress() {
  const run = displayRun();
  const badge = $('#runStatusBadge');
  const cancelBtn = $('#btnCancel');
  if (!run) {
    badge.textContent = '空闲'; badge.className = 'status-badge';
    $('#progressBar').style.width = '0%';
    $('#progressMeta').textContent = '尚未开始';
    $('#progressSteps').innerHTML = '<div class="empty">在“① 安装计划”选择场景并点击“开始安装”</div>';
    cancelBtn.disabled = true;
    return;
  }
  badge.textContent = RUN_STATUS_LABEL[run.status] || run.status;
  badge.className = 'status-badge ' + run.status;
  const steps = run.plan.steps;
  const done = steps.filter((s) => s.status === 'done' || s.rollback).length;
  const failed = steps.filter((s) => s.status === 'failed').length;
  const pct = Math.round((done + failed) / steps.length * 100);
  $('#progressBar').style.width = pct + '%';
  const running = steps.find((s) => s.status === 'running');
  $('#progressMeta').innerHTML =
    `<span>运行 ${esc(run.id)} · 场景 ${esc(run.scenario || run.mode)}</span>` +
    `<span>${done}/${steps.length} 步已落日志${failed ? ' · 失败 ' + failed : ''} · ${pct}%</span>`;
  $('#progressSteps').innerHTML = steps.map((st, i) => planStepRow(st, i, true)).join('');
  bindCompareButtons($('#progressSteps'));
  if (run.status === 'running') {
    cancelBtn.disabled = false;
    cancelBtn.textContent = '取消安装（反序恢复）';
  } else if (run.status === 'completed') {
    cancelBtn.disabled = false;
    cancelBtn.textContent = '取消 / 撤销本次安装（反序回滚）';
  } else {
    cancelBtn.disabled = true;
    cancelBtn.textContent = '取消安装';
  }

  // Sync step selects with the running plan if the preview differs.
  syncSelectsFromRun(run);
}

function syncSelectsFromRun(run) {
  const steps = run.plan.steps;
  const fill = (id, placeholder) => {
    const sel = $('#' + id);
    if (!sel) return;
    if (sel.dataset.runId === run.id) return;
    sel.dataset.runId = run.id;
    sel.innerHTML = placeholder + steps.map((s) => `<option value="${esc(s.id)}">${esc(s.id)}</option>`).join('');
  };
  fill('extStepSelect', '<option value="">（选择文件步骤）</option>');
}

/* ---------------- render: recovery / conflicts ---------------- */

function renderRecovery() {
  const banner = $('#recoveryBanner');
  const rec = S ? S.recovered : null;
  const cur = S ? S.current : null;
  const interrupted = rec || (cur && cur.status === 'interrupted' ? cur : null);

  if (interrupted) {
    const doneIds = interrupted.plan.steps.filter((s) => s.status === 'done').map((s) => s.id);
    const pendingIds = interrupted.plan.steps.filter((s) => s.status !== 'done').map((s) => s.id);
    banner.className = 'banner warn';
    banner.innerHTML = `
      <h3>⚠ 检测到未完成的安装（可恢复日志）</h3>
      <div>运行 <code>${esc(interrupted.id)}</code> 在步骤 <b>${esc(doneIds.join(', ') || '—')}</b> 完成后中断。</div>
      <div>已执行：<code>${esc(doneIds.join(', ') || '无')}</code>；未执行：<code>${esc(pendingIds.join(', ') || '无')}</code>。</div>
      <div class="row wrap">
        <button class="btn primary" id="bannerContinue">继续安装（跳过已完成步骤）</button>
        <button class="btn danger" id="bannerRollback">反序回滚已完成步骤</button>
      </div>`;
    $('#bannerContinue').onclick = () => resume('continue');
    $('#bannerRollback').onclick = () => resume('rollback');
  } else if (cur && (cur.status === 'rollback-conflict' || cur.status === 'rolled-back')) {
    banner.className = cur.status === 'rollback-conflict' ? 'banner error' : 'banner info';
    banner.innerHTML = cur.status === 'rollback-conflict'
      ? `<h3>回滚完成，但存在 ${cur.conflicts.length} 个冲突</h3><div>外部修改已保留，未用备份覆盖。详见下方冲突报告与文件对照。</div>`
      : `<h3>已按反序恢复</h3><div>${esc(cur.reason || '')}</div>`;
  } else if (cur && cur.status === 'completed') {
    banner.className = 'banner info';
    banner.innerHTML = `<h3>安装完成</h3><div>全部步骤已执行并写入日志。可在“④ 可恢复日志”查看记录，或在步骤行打开文件对照。</div>`;
  } else {
    banner.className = 'banner info';
    banner.innerHTML = `<h3>暂无中断记录</h3><div>运行“案例 recovery”并在 step2 后中断（或使用真实崩溃），重新加载后这里会出现恢复入口。</div>`;
  }
  renderConflicts();
}

function renderConflicts() {
  const el = $('#conflictList');
  const runs = [S && S.current, S && S.recovered].filter(Boolean);
  const conflicts = [];
  for (const r of runs) for (const c of (r.conflicts || [])) conflicts.push({ run: r.id, c });
  if (!conflicts.length) {
    el.innerHTML = '<div class="empty">没有回滚冲突。正常回滚会恢复原字节与权限；若目标在安装期间被其他程序修改，会在此列出并保留修改。</div>';
    return;
  }
  el.innerHTML = conflicts.map(({ run, c }) => `
    <div class="conflict-card">
      <h3>⚠ 冲突：${esc(c.path)} <span class="badge conflict">保留外部修改</span></h3>
      <div>${esc(c.detail)}</div>
      <table>
        <tr><td class="k">运行 / 步骤</td><td><code>${esc(run)}</code> / <code>${esc(c.stepId)}</code></td></tr>
        <tr><td class="k">原因</td><td>${esc(c.reason)}</td></tr>
        <tr><td class="k">当前磁盘</td><td><code>${esc(c.currentSha256 || '—')}</code> · ${c.currentSize} 字节</td></tr>
        <tr><td class="k">安装写入</td><td><code>${esc(c.installedSha256 || '—')}</code></td></tr>
        <tr><td class="k">覆盖前备份</td><td><code>${esc(c.backupSha256 || '无（新文件）')}</code></td></tr>
        <tr><td class="k">时间</td><td>${esc(c.at)}</td></tr>
      </table>
      <div class="step-actions"><button class="link-btn" data-compare-run="${esc(run)}" data-compare="${esc(c.stepId)}">打开文件对照视图</button></div>
    </div>`).join('');
  bindCompareButtons(el);
}

/* ---------------- journal / live log ---------------- */

function appendLiveLog(ev) {
  const box = $('#liveLog');
  const line = document.createElement('div');
  line.className = 'log-line';
  const data = ev.data ? safeShort(ev.data) : '';
  line.innerHTML = `<span class="t">${esc(ev.time ? ev.time.slice(11, 23) : '')}</span> ` +
    `<span class="ty ${esc(ev.type)}">${esc(ev.type)}</span> ${esc(ev.stepId || '')} ${esc(data)}`;
  box.appendChild(line);
  while (box.children.length > 300) box.removeChild(box.firstChild);
  box.scrollTop = box.scrollHeight;
}
function safeShort(raw) {
  try {
    const o = JSON.parse(raw);
    if (o && typeof o === 'object') {
      if (o.status) return 'status=' + o.status;
      if (o.rollback) return 'rollback=' + o.rollback;
      if (o.message) return String(o.message).slice(0, 120);
      if (o.reason) return String(o.reason).slice(0, 120);
      if (o.relPath) return o.relPath + ' ' + (o.sha256 || '').slice(0, 10);
      if (o.action) return 'action=' + o.action;
    }
    return JSON.stringify(o).slice(0, 160);
  } catch { return String(raw).slice(0, 160); }
}

async function refreshJournal() {
  try {
    const d = await api('/api/journal?limit=300');
    $('#journalView').textContent = d.events.map((e) => JSON.stringify(e)).join('\n') || '（日志为空）';
  } catch (e) {
    $('#journalView').textContent = '日志读取失败: ' + e.message;
  }
}

/* ---------------- compare modal + diff ---------------- */

function bindCompareButtons(root) {
  root.querySelectorAll('[data-compare]').forEach((btn) => {
    btn.addEventListener('click', () => openCompare(btn.dataset.compareRun || '', btn.dataset.compare));
  });
}

async function openCompare(runId, stepId) {
  try {
    const q = new URLSearchParams({ stepId });
    if (runId) q.set('runId', runId);
    const d = await api('/api/compare?' + q.toString());
    renderCompare(d.compare);
    $('#compareModal').classList.remove('hidden');
  } catch (e) {
    toast('对照视图加载失败: ' + e.message);
  }
}

function renderCompare(v) {
  $('#compareTitle').textContent = '文件对照：' + (v.step.relPath || v.step.id) + '（' + KIND_META[v.step.kind].label + '）';
  const sides = [];
  if (v.backup) sides.push(['覆盖前备份（原始字节+权限）', v.backup, 'backup']);
  if (v.installed) sides.push(['安装写入版本', v.installed, 'installed']);
  sides.push(['当前磁盘（可能被外部修改）', v.current || { exists: false }, 'current']);
  $('#compareMeta').innerHTML = sides.map(([name, s]) =>
    `<span><b>${esc(name)}</b>: ${s.exists === false ? '不存在' : `${fmtBytes(s.size)} · ${esc(s.mode || '')} · <code>${esc(shortSHA(s.sha256))}</code>`}</span>`
  ).join('') + (v.conflict ? `<span class="disk-warn">⚠ ${esc(v.conflict.reason)}</span>` : '');

  const pairBar = $('#comparePair');
  pairBar.innerHTML =
    `<label>差异对照
      <select id="diffPairSelect">
        <option value="backup-current">原始备份 ↔ 当前磁盘（回滚判定）</option>
        <option value="installed-current">安装写入 ↔ 当前磁盘（外部篡改判定）</option>
        <option value="backup-installed">原始备份 ↔ 安装写入（覆盖内容）</option>
      </select></label>`;
  const body = $('#compareBody');
  const renderPair = () => {
    const mode = $('#diffPairSelect').value;
    const [leftKey, rightKey] = mode.split('-');
    const left = sideText(v, leftKey);
    const right = sideText(v, rightKey);
    body.innerHTML = diffView(left, right, leftKey, rightKey);
  };
  $('#diffPairSelect').addEventListener('change', renderPair);
  renderPair();
}
function sideText(v, key) {
  const s = v[key];
  return s && s.exists !== false ? s.text : '';
}

/* Line LCS diff rendered as two synchronized columns. */
function diffLines(a, b) {
  const A = a.split('\n'), B = b.split('\n');
  const n = A.length, m = B.length;
  const dp = Array.from({ length: n + 1 }, () => new Int32Array(m + 1));
  for (let i = n - 1; i >= 0; i--) for (let j = m - 1; j >= 0; j--) {
    dp[i][j] = A[i] === B[j] ? dp[i + 1][j + 1] + 1 : Math.max(dp[i + 1][j], dp[i][j + 1]);
  }
  const ops = [];
  let i = 0, j = 0;
  while (i < n && j < m) {
    if (A[i] === B[j]) { ops.push({ t: 'ctx', a: A[i], b: B[j] }); i++; j++; }
    else if (dp[i + 1][j] >= dp[i][j + 1]) { ops.push({ t: 'del', a: A[i], b: '' }); i++; }
    else { ops.push({ t: 'add', a: '', b: B[j] }); j++; }
  }
  while (i < n) { ops.push({ t: 'del', a: A[i++], b: '' }); }
  while (j < m) { ops.push({ t: 'add', a: '', b: B[j++] }); }
  return ops;
}
function diffView(a, b, leftName, rightName) {
  const ops = diffLines(a, b);
  const leftRows = [], rightRows = [];
  let ln = 0, rn = 0;
  for (const op of ops) {
    if (op.t === 'ctx') {
      ln++; rn++;
      leftRows.push(`<span class="diff-line ctx"><span class="diff-gutter">${ln}</span>${esc(op.a) || ' '}</span>`);
      rightRows.push(`<span class="diff-line ctx"><span class="diff-gutter">${rn}</span>${esc(op.b) || ' '}</span>`);
    } else if (op.t === 'del') {
      ln++;
      leftRows.push(`<span class="diff-line del"><span class="diff-gutter">${ln}</span>${esc(op.a) || ' '}</span>`);
      rightRows.push(`<span class="diff-line ctx">&nbsp;</span>`);
    } else {
      rn++;
      leftRows.push(`<span class="diff-line ctx">&nbsp;</span>`);
      rightRows.push(`<span class="diff-line add"><span class="diff-gutter">${rn}</span>${esc(op.b) || ' '}</span>`);
    }
  }
  return `<div class="compare-grid">
    <div class="compare-col"><h4>${esc(leftName)}</h4><pre class="diff-pre">${leftRows.join('')}</pre></div>
    <div class="compare-col"><h4>${esc(rightName)}</h4><pre class="diff-pre">${rightRows.join('')}</pre></div>
  </div>`;
}

$('#btnCloseCompare').addEventListener('click', () => $('#compareModal').classList.add('hidden'));
$('#compareModal').addEventListener('click', (e) => { if (e.target === $('#compareModal')) $('#compareModal').classList.add('hidden'); });

/* ---------------- actions ---------------- */

async function startRun() {
  const scenario = $('#scenarioSelect').value;
  const body = { mode: scenario === 'package' ? 'package' : 'scenario', scenario };
  if (scenario !== 'package') body.seed = true;
  const fail = $('#failStepSelect').value;
  const crash = $('#crashStepSelect').value;
  if (fail) body.failStepId = fail;
  if (crash) body.crashAfterStep = crash;
  try {
    await api('/api/runs', { method: 'POST', body });
    toast('安装已开始');
    switchTab('progress');
    await refreshState();
  } catch (e) { toast('无法开始: ' + e.message); }
}

async function cancelRun() {
  try {
    const run = S && S.current;
    if (run && run.status === 'running') {
      await api('/api/cancel', { method: 'POST' });
      toast('已请求取消，正在反序恢复…');
    } else {
      // The install finished before the external tamper: the abstract "cancel"
      // maps to compensating the last run from its journaled backups/hashes.
      await api('/api/resume', { method: 'POST', body: { action: 'rollback' } });
      toast('已请求撤销，正在按日志反序回滚…');
    }
    await refreshState();
  } catch (e) { toast('取消/回滚失败: ' + e.message); }
}

async function resume(action) {
  try {
    await api('/api/resume', { method: 'POST', body: { action } });
    toast(action === 'rollback' ? '正在按日志回滚…' : '正在从日志恢复并继续…');
    switchTab('progress');
    await refreshState();
  } catch (e) { toast('恢复失败: ' + e.message); }
}

async function resetEnv() {
  const scenario = $('#scenarioSelect').value;
  const seed = scenario === 'package' ? 'package' : scenario;
  if (!confirm('将清空并重建指定临时目录 ' + (S ? S.root : '') + ' 下的全部演示文件与日志，继续？')) return;
  try {
    await api('/api/reset', { method: 'POST', body: { seed } });
    toast('演示环境已重置（种子: ' + seed + '）');
    await Promise.all([refreshState(), loadPreview()]);
  } catch (e) { toast('重置失败: ' + e.message); }
}

async function externalModify() {
  const stepId = $('#extStepSelect').value;
  const content = $('#extContent').value;
  const body = { content };
  if (stepId) body.stepId = stepId;
  try {
    await api('/api/debug/external-modify', { method: 'POST', body });
    toast('已模拟外部程序写入: ' + content);
    await refreshState();
  } catch (e) { toast('外部修改失败: ' + e.message); }
}

async function autoCounterexample() {
  $('#scenarioSelect').value = 'counterexample';
  await loadPreview();
  $('#failStepSelect').value = '';
  $('#crashStepSelect').value = '';
  await startRun();
  // Wait for the write step to become done, then tamper and cancel.
  const t0 = Date.now();
  while (Date.now() - t0 < 15000) {
    await refreshState();
    const run = S && S.current;
    const st = run && run.plan.steps.find((s) => s.id === 'write-newfile');
    if (st && st.status === 'done') break;
    if (run && (run.status === 'rolled-back' || run.status === 'rollback-conflict')) {
      toast('场景已结束（未检测到写入步骤）'); return;
    }
    await sleep(120);
  }
  $('#extStepSelect').value = 'write-newfile';
  $('#extContent').value = 'v2';
  await externalModify();
  await sleep(250);
  await cancelRun();
  const t1 = Date.now();
  while (Date.now() - t1 < 10000) {
    await refreshState();
    const r = S && S.current;
    if (r && (r.status === 'rollback-conflict' || r.status === 'rolled-back')) break;
    await sleep(150);
  }
  switchTab('recovery');
}

async function interruptRecoveryDemo() {
  $('#scenarioSelect').value = 'recovery';
  await loadPreview();
  $('#crashStepSelect').value = '';
  $('#failStepSelect').value = '';
  // Use in-process interruption after step2 so the page stays connected.
  const body = { mode: 'scenario', scenario: 'recovery', seed: true, interruptAfterStep: 'step2' };
  await api('/api/runs', { method: 'POST', body });
  switchTab('progress');
  const t0 = Date.now();
  while (Date.now() - t0 < 15000) {
    await refreshState();
    const run = S && S.current;
    if (run && run.status === 'interrupted') break;
    await sleep(120);
  }
  toast('已模拟进程在 step2 后中断；现在重启引擎重放日志');
  await api('/api/restart-engine', { method: 'POST' });
  await refreshState();
  switchTab('recovery');
}

async function restartEngine() {
  try {
    await api('/api/restart-engine', { method: 'POST' });
    await refreshState();
    toast('引擎已按 journal.jsonl 重新加载');
    switchTab('recovery');
  } catch (e) { toast('重启引擎失败: ' + e.message); }
}

function switchTab(name) {
  const btn = document.querySelector(`.tab[data-tab="${name}"]`);
  if (btn) btn.click();
}

/* ---------------- wire up ---------------- */

$('#btnStart').addEventListener('click', startRun);
$('#btnCancel').addEventListener('click', cancelRun);
$('#btnResumeContinue').addEventListener('click', () => resume('continue'));
$('#btnResumeRollback').addEventListener('click', () => resume('rollback'));
$('#btnReset').addEventListener('click', resetEnv);
$('#btnPreview').addEventListener('click', loadPreview);
$('#btnExternal').addEventListener('click', externalModify);
$('#btnAutoCounter').addEventListener('click', autoCounterexample);
$('#btnInterruptRecovery').addEventListener('click', interruptRecoveryDemo);
$('#btnRestartEngine').addEventListener('click', restartEngine);
$('#btnRefreshJournal').addEventListener('click', refreshJournal);
$('#scenarioSelect').addEventListener('change', loadPreview);

async function boot() {
  connectSSE();
  await refreshState();
  await loadPreview();
  renderRecovery();
  pollTimer = setInterval(refreshState, 800);
  journalTimer = setInterval(() => {
    if ($('#tab-journal').classList.contains('active')) refreshJournal();
  }, 3000);
}
boot();
