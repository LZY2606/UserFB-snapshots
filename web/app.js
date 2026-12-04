/* 内网桌面应用安装向导 —— 浏览器端（原生 JS，无依赖）。
 * 所有文件操作都由 Go 后端 internal/wizard 执行；本文件只负责计划渲染、
 * SSE 进度、取消/恢复控制、结果与文件对照视图。 */
(() => {
  'use strict';
  const $ = (id) => document.getElementById(id);

  const CAT_LABEL = { new: '新建文件', overwrite: '覆盖旧文件', config: '生成配置', dir: '目录' };
  const STATUS_LABEL = {
    pending: '等待中', running: '执行中', done: '已完成', failed: '失败', skipped: '已跳过(日志)'
  };
  const TERMINAL = ['completed', 'cancelled', 'rolled_back', 'rollback_conflict', 'rollback_failed'];

  const state = {
    plan: null,
    journal: null,
    filter: 'all',
    running: false,
    compareRel: null,
    compareMode: 'plan',
    logCount: 0,
  };

  // --------------------------------------------------------------- helpers
  function esc(s) {
    return String(s ?? '').replace(/[&<>"']/g, (c) =>
      ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
  }
  function fmtBytes(n) {
    if (n == null || Number.isNaN(n)) return '–';
    if (n < 1024) return n + ' B';
    const u = ['KB', 'MB', 'GB']; let v = n, i = -1;
    while (v >= 1024 && i < u.length - 1) { v /= 1024; i++; }
    return v.toFixed(1) + ' ' + u[i];
  }
  function fmtMode(m) { return m ? '0' + (m & 0o777).toString(8) : '–'; }
  function fmtTime(t) { try { return new Date(t).toLocaleTimeString('zh-CN', { hour12: false }); } catch { return ''; } }

  async function api(path, opts = {}) {
    const res = await fetch(path, {
      headers: { 'Content-Type': 'application/json' },
      ...opts,
    });
    let data = null;
    try { data = await res.json(); } catch { /* non-json */ }
    if (!res.ok || (data && data.ok === false)) {
      throw new Error(data?.error || `请求失败 HTTP ${res.status}`);
    }
    return data;
  }

  function appendLog(msg, level = 'info') {
    const box = $('console');
    const line = document.createElement('div');
    line.className = 'log-' + level;
    line.textContent = `[${fmtTime(new Date())}] ${msg}`;
    box.appendChild(line);
    while (box.children.length > 400) box.removeChild(box.firstChild);
    box.scrollTop = box.scrollHeight;
    state.logCount++;
  }

  // --------------------------------------------------------------- stages
  function switchStage(name) {
    document.querySelectorAll('.stage').forEach((el) => el.classList.toggle('active', el.id === 'stage-' + name));
    document.querySelectorAll('.step-tab').forEach((el) => el.classList.toggle('active', el.dataset.stage === name));
    if (name === 'result') { renderResult(); refreshTree(); }
  }
  document.querySelectorAll('.step-tab').forEach((tab) => {
    tab.addEventListener('click', () => switchStage(tab.dataset.stage));
  });
  $('backToPlanBtn').addEventListener('click', () => switchStage('plan'));
  $('gotoResultBtn').addEventListener('click', () => switchStage('result'));

  // --------------------------------------------------------------- plan view
  function renderPlan() {
    const plan = state.plan;
    if (!plan) return;
    const steps = plan.steps || [];
    const writes = steps.filter((s) => s.kind === 'write');
    const dirs = steps.filter((s) => s.kind === 'mkdir');
    const counts = {
      new: writes.filter((s) => s.category === 'new').length,
      overwrite: writes.filter((s) => s.category === 'overwrite').length,
      config: writes.filter((s) => s.category === 'config').length,
      dir: dirs.length,
    };
    $('countNew').textContent = counts.new;
    $('countOverwrite').textContent = counts.overwrite;
    $('countConfig').textContent = counts.config;
    $('countDirs').textContent = counts.dir;
    $('filterAll').textContent = writes.length + dirs.length;
    $('filterNew').textContent = counts.new;
    $('filterOverwrite').textContent = counts.overwrite;
    $('filterConfig').textContent = counts.config;

    // disk preview
    const d = plan.disk || {};
    $('diskNew').textContent = fmtBytes(d.newContentBytes);
    $('diskBak').textContent = fmtBytes(d.backupBytes);
    $('diskLog').textContent = fmtBytes(d.logHeadroom + (d.stateBytes || 0));
    $('diskFree').textContent = d.freeBytes >= 0 ? fmtBytes(d.freeBytes) + ' 可用' : '未知';
    const scale = Math.max(d.peakBytes || 1, d.freeBytes > 0 ? d.freeBytes : 0, 1);
    const setBar = (id, v) => { $(id).style.width = Math.max(2, Math.min(100, (v / scale) * 100)) + '%'; };
    setBar('barNew', d.newContentBytes || 0);
    setBar('barBak', d.backupBytes || 0);
    setBar('barLog', d.logHeadroom + (d.stateBytes || 0));
    if (d.freeBytes >= 0) $('barFree').style.width = Math.min(100, (d.freeBytes / scale) * 100) + '%';
    const verdict = $('diskVerdict');
    if (d.freeBytes >= 0) {
      verdict.textContent = d.enough ? `空间充足：峰值约 ${fmtBytes(d.peakBytes)}` : `空间不足：需要 ${fmtBytes(d.peakBytes)}，可用 ${fmtBytes(d.freeBytes)}`;
      verdict.className = 'disk-verdict ' + (d.enough ? 'ok' : 'bad');
    } else {
      verdict.textContent = `预计峰值 ${fmtBytes(d.peakBytes)}`;
      verdict.className = 'disk-verdict ok';
    }
    $('diskFormula').textContent =
      `峰值需求 = 新内容 ${fmtBytes(d.newContentBytes)} + 覆盖备份 ${fmtBytes(d.backupBytes)} + 日志余量 ${fmtBytes(d.logHeadroom)} + 现有状态 ${fmtBytes(d.stateBytes || 0)} = ${fmtBytes(d.peakBytes)}`;

    // table rows (entry-level: write steps + mkdir steps)
    const body = $('planBody');
    body.innerHTML = '';
    const rows = [...dirs, ...writes].sort((a, b) => a.seq - b.seq);
    if (!rows.length) {
      body.innerHTML = '<tr><td colspan="6" class="empty">清单中没有可执行条目。</td></tr>';
      return;
    }
    for (const s of rows) {
      const tr = document.createElement('tr');
      tr.dataset.cat = s.category || 'dir';
      const cat = s.category || 'dir';
      const stateCell = s.existsBefore
        ? (s.kind === 'write' && cat === 'config'
            ? `<span class="state-old">已存在配置 · 将先备份 (${fmtBytes(s.sizeBefore)})</span>`
            : `<span class="state-old">已存在 · 将覆盖并备份 (${fmtBytes(s.sizeBefore)})</span>`)
        : `<span class="state-missing">${s.kind === 'mkdir' ? '不存在 · 将创建' : '不存在 · 新建'}</span>`;
      const plannedSize = s.plannedBytes != null ? s.plannedBytes : (s.sizeBefore || 0);
      tr.innerHTML = `
        <td><span class="badge badge-${cat}">${CAT_LABEL[cat] || cat}</span></td>
        <td class="path-cell">${esc(s.rel || s.label)}</td>
        <td class="size-cell">${s.kind === 'mkdir' ? '–' : fmtBytes(plannedSize)}</td>
        <td class="mode-cell">${s.mode ? fmtMode(s.mode) : (s.kind === 'mkdir' ? '0755' : '0644')}</td>
        <td>${stateCell}</td>
        <td>${s.kind === 'write' ? `<button class="btn-link" data-compare="${esc(s.rel)}">对照视图</button>` : '–'}</td>`;
      body.appendChild(tr);
    }
    applyFilter();

    // fault select
    const sel = $('faultStep');
    const prev = sel.value;
    sel.innerHTML = '<option value="">不注入故障（正常安装）</option>';
    for (const s of plan.steps || []) {
      const opt = document.createElement('option');
      opt.value = s.id;
      opt.textContent = `${s.seq}. [${s.kind}] ${s.label || s.id}`;
      sel.appendChild(opt);
    }
    if (prev) sel.value = prev;
  }

  document.querySelectorAll('.filter').forEach((btn) => {
    btn.addEventListener('click', () => {
      document.querySelectorAll('.filter').forEach((b) => b.classList.toggle('active', b === btn));
      state.filter = btn.dataset.filter;
      applyFilter();
    });
  });
  function applyFilter() {
    document.querySelectorAll('#planBody tr[data-cat]').forEach((tr) => {
      tr.classList.toggle('row-hidden', state.filter !== 'all' && tr.dataset.cat !== state.filter);
    });
  }

  $('planBody').addEventListener('click', (e) => {
    const btn = e.target.closest('button[data-compare]');
    if (btn) openCompare(btn.dataset.compare, 'plan');
  });

  // --------------------------------------------------------------- progress
  function renderProgress() {
    const j = state.journal;
    const list = $('stepList');
    if (!j) { list.innerHTML = ''; return; }
    const steps = j.steps || [];
    list.innerHTML = '';
    let finished = 0;
    for (const s of steps) {
      if (s.status === 'done') finished++;
      if (s.status === 'failed') finished++;
      const li = document.createElement('li');
      li.className = 'step-item status-' + (s.status || 'pending');
      let icon = s.seq;
      let tag = STATUS_LABEL[s.status] || s.status;
      if (s.status === 'done') icon = '✓';
      if (s.status === 'failed') icon = '✕';
      if (s.status === 'running') icon = '…';
      if (s.status === 'skipped') icon = '↷';
      const conflicted = s.result && s.result.restoreAction === 'kept-external-modification';
      if (conflicted) { li.classList.add('rollback-conflict'); tag = '回滚冲突·已保留'; icon = '!'; }
      li.innerHTML = `
        <span class="dot">${icon}</span>
        <span class="step-label" title="${esc(s.label || s.id)}">${esc(s.label || s.id)}</span>
        <span class="step-tag">${esc(tag)}</span>`;
      list.appendChild(li);
    }
    const pct = steps.length ? Math.round((finished / steps.length) * 100) : 0;
    $('progressPct').textContent = pct + '%';
    const fill = $('progressFill');
    fill.style.width = pct + '%';
    const terminal = TERMINAL.includes(j.status);
    fill.classList.toggle('danger', j.status === 'rolled_back' || j.status === 'rollback_conflict' || j.status === 'rollback_failed' || j.status === 'cancelled');
    $('cancelBtn').disabled = !state.running;
    const extBtn = $('externalEditBtn');
    if (extBtn) extBtn.disabled = !state.running;
    $('startBtn').disabled = state.running;
    $('gotoResultBtn').classList.toggle('hidden', !(terminal || !state.running && j.status !== 'new'));
    $('statusPill').dataset.status = j.status || 'idle';
    $('statusPill').textContent = statusText(j.status);
  }

  function statusText(st) {
    return ({
      new: '待开始', running: '安装中', completed: '安装完成',
      cancelled: '已取消·已恢复', rolled_back: '失败·已回滚',
      rollback_conflict: '回滚完成·有冲突', rollback_failed: '回滚失败',
      rolling_back: '正在反序恢复',
    })[st] || st || '待开始';
  }

  function applyJournal(j) {
    if (!j) return;
    state.journal = j;
    renderProgress();
    renderRecoveryBanner();
  }

  function renderRecoveryBanner() {
    const j = state.journal;
    const banner = $('recoveryBanner');
    // A stale 'running' journal in a fresh server process means interruption.
    const interrupted = j && j.status === 'running' && !state.running;
    banner.classList.toggle('hidden', !interrupted);
    if (interrupted) {
      const done = (j.steps || []).filter((s) => s.status === 'done').map((s) => s.id);
      const pending = (j.steps || []).filter((s) => s.status !== 'done').map((s) => s.id);
      $('recoveryText').textContent =
        `会话 ${j.sessionId}：已完成 ${done.length} 步（${done.join('、') || '无'}）；未执行 ${pending.length} 步（${pending.join('、') || '无'}）。日志已持久化，继续时会跳过已完成步骤。`;
    }
  }

  // --------------------------------------------------------------- actions
  $('startBtn').addEventListener('click', async () => {
    const stepId = $('faultStep').value;
    const kind = $('faultKind').value;
    const delayMs = Number($('delayMs').value || 0);
    const body = { delayMs };
    if (stepId) body.fault = { stepId, kind, message: kind === 'crash' ? `模拟进程中断：在 ${stepId} 落盘后退出` : `可控失败点：${stepId} 写入失败` };
    try {
      await api('/api/install', { method: 'POST', body: JSON.stringify(body) });
      state.running = true;
      $('console').innerHTML = '';
      appendLog(`已启动安装（${state.plan?.steps.length || 0} 个步骤${stepId ? '，故障点=' + stepId + ' / ' + kind : ''}）`, 'info');
      switchStage('progress');
      renderProgress();
    } catch (e) {
      appendLog('启动失败：' + e.message, 'err');
      alert('无法启动安装：' + e.message);
    }
  });

  $('cancelBtn').addEventListener('click', async () => {
    try {
      await api('/api/cancel', { method: 'POST' });
      appendLog('已请求取消：将在当前步骤边界停止，并按反序恢复', 'warn');
      $('cancelBtn').disabled = true;
    } catch (e) {
      appendLog('取消请求失败：' + e.message, 'err');
    }
  });

  $('resumeBtn').addEventListener('click', async () => {
    try {
      await api('/api/resume', { method: 'POST', body: JSON.stringify({ delayMs: Number($('delayMs').value || 0) }) });
      state.running = true;
      appendLog('从 journal 恢复执行：已完成步骤跳过，仅执行未完成动作', 'info');
      switchStage('progress');
      renderProgress();
    } catch (e) { alert('恢复失败：' + e.message); }
  });

  $('manualRollbackBtn').addEventListener('click', async () => {
    try {
      await api('/api/rollback', { method: 'POST' });
      appendLog('已请求按日志反序回滚（重启后补偿）', 'warn');
      switchStage('progress');
    } catch (e) { alert('回滚失败：' + e.message); }
  });

  $('seedBtn').addEventListener('click', async () => {
    try {
      const data = await api('/api/seed-demo', { method: 'POST' });
      state.plan = data.plan;
      renderPlan();
      appendLog('已写入旧版本现场文件：' + (data.seeded || []).join('、'), 'ok');
      alert('已在目标目录预置旧版本文件。\n现在计划中会出现“覆盖旧文件”条目与备份占用，可点击“对照视图”查看差异。');
    } catch (e) { alert('预置失败：' + e.message); }
  });

  $('resetBtn').addEventListener('click', async () => {
    if (!confirm('重置将删除 <root>/.wizard-state 中的 journal 与备份，并按当前目录现状重新生成计划。确定？')) return;
    try {
      const data = await api('/api/reset', { method: 'POST' });
      state.plan = data.plan;
      state.journal = null;
      state.running = false;
      $('console').innerHTML = '';
      renderPlan();
      renderProgress();
      switchStage('plan');
      appendLog('会话已重置', 'info');
    } catch (e) { alert('重置失败：' + e.message); }
  });

  $('againBtn').addEventListener('click', async () => {
    try {
      const data = await api('/api/reset', { method: 'POST' });
      state.plan = data.plan; state.journal = null; state.running = false;
      renderPlan(); renderProgress(); switchStage('plan');
    } catch (e) { alert('重置失败：' + e.message); }
  });

  $('clearLogBtn').addEventListener('click', () => { $('console').innerHTML = ''; });

  $('externalEditBtn').addEventListener('click', async () => {
    try {
      const data = await api('/api/demo-external-edit', { method: 'POST', body: JSON.stringify({}) });
      const e = data.edit || {};
      appendLog(`外部程序已直接改写 ${e.rel}（当前哈希 ${(e.sha256 || '').slice(0, 12)}…）；现在点击“取消安装”，回滚将保留该修改并报告冲突`, 'warn');
    } catch (e) {
      appendLog('模拟外部修改失败：' + e.message, 'err');
    }
  });

  // --------------------------------------------------------------- result
  function renderResult() {
    const j = state.journal;
    const card = $('resultCard');
    const icon = $('resultIcon');
    const title = $('resultTitle');
    const desc = $('resultDesc');
    card.className = 'result-card';
    if (!j || j.status === 'new') {
      icon.textContent = '–'; title.textContent = '尚未执行安装';
      desc.textContent = '在“计划预览”中确认计划后点击“开始安装”。';
      $('rollbackReport').classList.add('hidden');
      $('conflictPanel').classList.add('hidden');
      return;
    }
    switch (j.status) {
      case 'completed':
        card.classList.add('kind-success'); icon.textContent = '✓';
        title.textContent = '安装完成';
        desc.textContent = `共 ${(j.steps || []).length} 个步骤全部完成，文件均已真实写入 ${j.root}。可查看文件树与对照视图。`;
        break;
      case 'cancelled':
        card.classList.add('kind-cancel'); icon.textContent = '↩';
        title.textContent = '用户取消，已按反序恢复';
        desc.textContent = '所有已执行动作已补偿：新建文件删除、覆盖文件恢复原字节与权限、预先存在的目录保留。';
        break;
      case 'rolled_back':
        card.classList.add('kind-failed'); icon.textContent = '✕';
        title.textContent = '某一步写入失败，已按反序恢复';
        desc.textContent = '失败步骤已记录在 journal；回滚报告如下，目标目录已回到安装前状态。';
        break;
      case 'rollback_conflict':
        card.classList.add('kind-conflict'); icon.textContent = '!';
        title.textContent = '回滚完成，但存在需要人工确认的冲突';
        desc.textContent = '安装期间有目标文件被其他程序修改；这些修改已保留，未用备份覆盖。';
        break;
      case 'rollback_failed':
        card.classList.add('kind-failed'); icon.textContent = '✕';
        title.textContent = '回滚过程中出现错误';
        desc.textContent = '请查看日志与 journal 中的 errors，按备份手工核对。';
        break;
      case 'running':
        card.classList.add('kind-cancel'); icon.textContent = '…';
        title.textContent = '安装进行中 / 进程中断待恢复';
        desc.textContent = '若服务刚重启，请使用上方恢复横幅继续或回滚。';
        break;
      default:
        title.textContent = statusText(j.status); desc.textContent = '';
    }

    const rb = j.rollback;
    if (rb) {
      $('rollbackReport').classList.remove('hidden');
      $('rbActions').textContent = rb.actions?.length || 0;
      $('rbRestored').textContent = rb.restored?.length || 0;
      $('rbDeleted').textContent = rb.deleted?.length || 0;
      $('rbConflicts').textContent = rb.kept?.length || 0;
      const list = $('rbActionList');
      list.innerHTML = '';
      for (const a of rb.actions || []) {
        const li = document.createElement('li');
        let cls = '';
        if (/恢复覆盖前|恢复原始/.test(a)) cls = 'act-restore';
        else if (/删除本次新建/.test(a)) cls = 'act-delete';
        else if (/冲突|保留|非空|修改/.test(a)) cls = 'act-conflict';
        else if (/失败|错误/.test(a)) cls = 'act-error';
        li.className = cls;
        li.textContent = '↺ ' + a;
        list.appendChild(li);
      }
    } else {
      $('rollbackReport').classList.add('hidden');
    }

    const conflicts = j.conflicts || [];
    const panel = $('conflictPanel');
    panel.classList.toggle('hidden', conflicts.length === 0);
    const cl = $('conflictList');
    cl.innerHTML = '';
    for (const c of conflicts) {
      const div = document.createElement('div');
      div.className = 'conflict-item';
      div.innerHTML = `
        <div class="cf-path">${esc(c.path)} <span class="hint">(${esc(c.type)})</span></div>
        <p>${esc(c.detail)}</p>
        <div class="conflict-hashes">安装后哈希: ${esc(c.expectedSha256 || '–')}<br/>回滚时当前哈希: ${esc(c.currentSha256 || '–')}</div>
        <div class="cf-actions">
          <button class="btn btn-sm btn-primary" data-conflict-compare="${esc(c.path)}">查看对照（安装写入 vs 当前保留）</button>
          <button class="btn btn-sm btn-ghost" data-conflict-compare-backup="${esc(c.path)}">查看备份 vs 当前</button>
        </div>`;
      cl.appendChild(div);
    }
  }
  $('conflictList')?.addEventListener('click', (e) => {
    const b1 = e.target.closest('button[data-conflict-compare]');
    const b2 = e.target.closest('button[data-conflict-compare-backup]');
    if (b1) openCompare(b1.dataset.conflictCompare, 'installed');
    if (b2) openCompare(b2.dataset.conflictCompareBackup, 'backup');
  });

  async function refreshTree() {
    try {
      const data = await api('/api/tree');
      const nodes = data.tree || [];
      if (!nodes.length) { $('treeView').textContent = '（根目录下暂无安装产物）'; return; }
      const lines = nodes.map((n) => {
        const depth = n.path.split('/').length - 1;
        const indent = '  '.repeat(depth);
        const perm = n.dir ? 'd' : '-';
        return `${indent}${perm}${fmtMode(n.mode)}  ${n.dir ? '' : fmtBytes(n.size).padStart(8) + '  '}${n.path.split('/').pop()}`;
      });
      $('treeView').textContent = lines.join('\n');
    } catch (e) { $('treeView').textContent = '文件树读取失败：' + e.message; }
  }
  $('refreshTreeBtn').addEventListener('click', refreshTree);

  // --------------------------------------------------------------- compare modal
  const modal = $('compareModal');
  function closeCompare() { modal.classList.add('hidden'); }
  $('compareClose').addEventListener('click', closeCompare);
  modal.addEventListener('click', (e) => { if (e.target === modal) closeCompare(); });
  document.addEventListener('keydown', (e) => { if (e.key === 'Escape') closeCompare(); });
  $('compareMode').addEventListener('change', () => {
    state.compareMode = $('compareMode').value;
    if (state.compareRel) loadCompare(state.compareRel, state.compareMode);
  });

  async function openCompare(rel, mode) {
    state.compareRel = rel;
    state.compareMode = mode || 'plan';
    $('compareMode').value = state.compareMode;
    modal.classList.remove('hidden');
    $('compareTitle').textContent = `文件对照 — ${rel}`;
    $('cmpA').innerHTML = '<span class="hint">加载中…</span>';
    $('cmpB').textContent = '';
    $('compareMeta').textContent = '';
    await loadCompare(rel, state.compareMode);
  }

  function renderDiffPanes(view) {
    const rows = view.rows || [];
    const aLines = [], bLines = [];
    for (const r of rows) {
      if (r.type === 'equal') {
        aLines.push(`<span class="diff-line equal"><span class="diff-no">${r.aNo ?? ''}</span>${esc(r.a) || ' '}</span>`);
        bLines.push(`<span class="diff-line equal"><span class="diff-no">${r.bNo ?? ''}</span>${esc(r.b) || ' '}</span>`);
      } else if (r.type === 'del') {
        aLines.push(`<span class="diff-line del"><span class="diff-no">${r.aNo ?? ''}</span>${esc(r.a) || ' '}</span>`);
        bLines.push(`<span class="diff-line"><span class="diff-no"></span> </span>`);
      } else {
        aLines.push(`<span class="diff-line"><span class="diff-no"></span> </span>`);
        bLines.push(`<span class="diff-line add"><span class="diff-no">${r.bNo ?? ''}</span>${esc(r.b) || ' '}</span>`);
      }
    }
    $('cmpA').innerHTML = aLines.join('') || '<span class="hint">（空）</span>';
    $('cmpB').innerHTML = bLines.join('') || '<span class="hint">（空）</span>';
    $('cmpAHead').textContent = `A · ${view.a.label}${view.a.sha256 ? '  ' + view.a.sha256.slice(0, 12) : ''}${view.a.mode ? '  mode ' + fmtMode(view.a.mode) : ''}  ${fmtBytes(view.a.size)}`;
    $('cmpBHead').textContent = `B · ${view.b.label}${view.b.exists ? '  ' + (view.b.sha256?.slice(0, 12) || '') + (view.b.mode ? '  mode ' + fmtMode(view.b.mode) : '') + '  ' + fmtBytes(view.b.size) : '（不存在）'}`;
    $('compareMeta').innerHTML = view.equal
      ? '<span class="state-ok">两侧字节一致 ✓</span>'
      : `<span class="state-old">两侧内容不同${view.binary ? '（二进制，按行展示可能不可读）' : ''}</span>`;
  }

  async function loadCompare(rel, mode) {
    try {
      const data = await api(`/api/compare?rel=${encodeURIComponent(rel)}&mode=${encodeURIComponent(mode)}`);
      renderDiffPanes(data.compare);
    } catch (e) {
      $('cmpA').innerHTML = `<span class="log-err">对照加载失败：${esc(e.message)}</span>`;
    }
  }

  // --------------------------------------------------------------- SSE + polling
  function handleEvent(ev) {
    if (!ev || !ev.type) return;
    switch (ev.type) {
      case 'snapshot':
        applyJournal(ev.journal);
        // Reconcile the in-process running flag: after a crash + server
        // restart the snapshot journal says "running" but no run is active
        // in the new process, which is exactly the recoverable state.
        syncState();
        if (ev.journal?.status === 'completed' || TERMINAL.includes(ev.journal?.status)) {
          renderResult();
        }
        break;
      case 'run-start':
        state.running = true;
        renderProgress();
        appendLog(ev.message || '开始执行', 'info');
        break;
      case 'step-start':
        appendLog(`▸ 步骤 ${ev.seq}：${ev.step?.label || ev.stepId}`, 'info');
        if (state.journal) { const s = state.journal.steps.find((x) => x.id === ev.stepId); if (s && ev.step) Object.assign(s, ev.step); }
        renderProgress();
        break;
      case 'step-done':
        appendLog(`✓ ${ev.step?.label || ev.stepId}`, 'ok');
        if (state.journal && ev.step) { const s = state.journal.steps.find((x) => x.id === ev.stepId); if (s) Object.assign(s, ev.step); }
        renderProgress();
        break;
      case 'step-skip':
        appendLog(`↷ 跳过已完成步骤：${ev.step?.label || ev.stepId}`, 'warn');
        if (state.journal && ev.step) { const s = state.journal.steps.find((x) => x.id === ev.stepId); if (s) Object.assign(s, ev.step); }
        renderProgress();
        break;
      case 'step-failed':
        appendLog('✕ ' + (ev.message || ev.step?.error || ev.stepId), 'err');
        if (state.journal && ev.step) { const s = state.journal.steps.find((x) => x.id === ev.stepId); if (s) Object.assign(s, ev.step); }
        renderProgress();
        break;
      case 'gate-waiting':
        appendLog('⏸ 屏障步骤等待放行（自动化演示）：' + ev.stepId, 'warn');
        break;
      case 'rollback-start':
        appendLog('↺ ' + ev.message, 'warn');
        break;
      case 'rollback-action':
        appendLog('↺ ' + ev.message, /冲突|保留/.test(ev.message) ? 'warn' : 'ok');
        break;
      case 'conflict':
        appendLog('⚠ 回滚冲突：' + (ev.conflict?.detail || ev.message), 'warn');
        break;
      case 'rollback-done':
        appendLog('恢复结束：' + ev.message, ev.report?.kept?.length ? 'warn' : 'ok');
        if (ev.journal) applyJournal(ev.journal);
        renderResult();
        break;
      case 'finished': {
        if (ev.journal) applyJournal(ev.journal);
        state.running = false;
        renderProgress();
        renderResult();
        const st = ev.status || ev.journal?.status;
        appendLog('终态：' + statusText(st), st === 'completed' ? 'ok' : (st === 'rollback_conflict' ? 'warn' : 'err'));
        if (st === 'completed' || TERMINAL.includes(st)) {
          setTimeout(() => switchStage('result'), 500);
        }
        break;
      }
      case 'crash':
        appendLog('💥 ' + ev.message, 'err');
        break;
      case 'external-edit':
        appendLog('⚠ ' + ev.message, 'warn');
        break;
      case 'log':
        appendLog(ev.message, 'info');
        break;
      default:
        if (ev.message) appendLog(ev.message, 'info');
    }
  }

  async function syncState() {
    try {
      const st = await api('/api/state');
      state.running = !!st.running;
      if (st.journal) applyJournal(st.journal);
      renderProgress();
      renderRecoveryBanner();
      if (TERMINAL.includes(st.journal?.status)) renderResult();
    } catch { /* server may be restarting; EventSource/poll will retry */ }
  }

  function connectEvents() {
    try {
      const es = new EventSource('/api/events');
      es.onmessage = (e) => { try { handleEvent(JSON.parse(e.data)); } catch { /* ignore */ } };
      es.onerror = () => { /* 浏览器会自动重连；轮询兜底 */ };
    } catch { /* EventSource unavailable: polling still works */ }
  }

  async function bootstrap() {
    try {
      const st = await api('/api/state');
      $('rootPath').textContent = st.root;
      const j = st.journal;
      if (j?.packageName) $('pkgName').textContent = `${j.packageName} ${j.packageVersion || ''}（journal 记录）`;
      else $('pkgName').textContent = 'package/manifest.json';
      state.running = !!st.running;
      applyJournal(j);
      renderResult();
    } catch (e) {
      $('rootPath').textContent = '无法连接后端：' + e.message;
      appendLog('状态加载失败：' + e.message, 'err');
    }
    try {
      const data = await api('/api/plan');
      state.plan = data.plan;
      if (!state.journal?.packageName && data.plan?.package) {
        $('pkgName').textContent = `${data.plan.package.displayName || data.plan.package.name} ${data.plan.package.version}`;
      }
      renderPlan();
    } catch (e) {
      $('planBody').innerHTML = `<tr><td colspan="6" class="empty">计划加载失败：${esc(e.message)}</td></tr>`;
    }
    connectEvents();
    // Polling reconciliation covers dropped SSE events and the crash-restart
    // window where the EventSource is reconnecting.
    setInterval(syncState, 2500);
  }

  bootstrap();
})();
