// Native-JS editor for the Go notebook engine. No frameworks, no arbitrary
// code: the browser only edits expressions and releases delayed replies.
(() => {
  'use strict';

  const $ = (sel, root = document) => root.querySelector(sel);
  const STATUS_LABEL = { latest: '最新', stale: '过期', running: '运行中', failed: '失败', idle: '未运行' };
  const DELAY_OPTIONS = ['0', '250', '800'];

  let state = { revision: 0, order: [], cells: [], runs: [], tasks: [], buckets: [] };
  let busy = false;
  // The last cycle report is client-side; clear it on the next action that
  // changes the notebook structurally.
  const cycleReport = { current: null };

  function toast(msg) {
    const el = $('#toast');
    el.textContent = msg;
    el.classList.add('show');
    clearTimeout(toast._t);
    toast._t = setTimeout(() => el.classList.remove('show'), 2600);
  }

  async function api(path, opts = {}) {
    const res = await fetch(path, {
      headers: { 'Content-Type': 'application/json' },
      ...opts
    });
    let body = null;
    try { body = await res.json(); } catch (_) { /* non-JSON */ }
    if (!res.ok) {
      const err = new Error((body && body.error && (body.error.message || body.error)) || res.statusText);
      err.status = res.status;
      err.body = body;
      throw err;
    }
    return body;
  }

  function cellById(id) { return state.cells.find(c => c.id === id); }
  function esc(s) { return String(s).replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c])); }

  // ---------- rendering ----------

  function render() {
    renderCells();
    renderReleases();
    renderRuns();
    renderCycle();
  }

  function renderCells() {
    const host = $('#cells');
    // Keep focus/caret in the expression being edited across re-renders.
    const active = document.activeElement;
    const focusInfo = active && active.dataset && active.dataset.key
      ? { key: active.dataset.key, start: active.selectionStart, end: active.selectionEnd }
      : null;

    host.innerHTML = '';
    if (state.cells.length === 0) {
      host.innerHTML = '<p class="hint">还没有单元，点“＋ 新单元”。</p>';
      return;
    }
    for (const c of state.cells) {
      const card = document.createElement('div');
      card.className = 'cell ' + c.status;
      card.dataset.id = c.id;

      const row = document.createElement('div');
      row.className = 'row';

      const idBadge = document.createElement('span');
      idBadge.className = 'rid';
      idBadge.textContent = c.id;
      idBadge.title = '稳定 ID；表达式用它引用本单元';

      const name = document.createElement('input');
      name.className = 'nameInput';
      name.value = c.name;
      name.setAttribute('aria-label', '显示名');
      name.dataset.key = 'name:' + c.id;
      name.onchange = () => patchCell(c.id, { name: name.value }).catch(showError);

      const expr = document.createElement('textarea');
      expr.className = 'expr';
      expr.value = c.expr;
      expr.setAttribute('aria-label', '表达式');
      expr.spellcheck = false;
      expr.rows = 1;
      expr.dataset.key = 'expr:' + c.id;
      expr.onchange = () => {
        cycleReport.current = null; // editing may resolve a reported cycle
        patchCell(c.id, { expr: expr.value }).catch(showError);
      };
      // Enter commits; Shift+Enter inserts a newline (whitespace is allowed).
      expr.onkeydown = (ev) => {
        if (ev.key === 'Enter' && !ev.shiftKey) { ev.preventDefault(); expr.blur(); }
        if (ev.key === 'Escape') { expr.value = c.expr; expr.blur(); }
      };
      autoGrow(expr);

      const delay = document.createElement('select');
      delay.className = 'delaySel';
      delay.setAttribute('aria-label', '延迟桶');
      delay.title = '仅测试面板控制；不属于表达式语法';
      for (const d of DELAY_OPTIONS) {
        const o = document.createElement('option');
        o.value = d; o.textContent = d + ' ms 桶';
        if (c.delay === d) o.selected = true;
        delay.appendChild(o);
      }
      delay.onchange = () => patchCell(c.id, { delay: delay.value }).catch(showError);

      const badge = document.createElement('span');
      badge.className = 'badge ' + c.status;
      badge.textContent = STATUS_LABEL[c.status] || c.status;
      badge.dataset.testid = 'status:' + c.id;

      const runBtn = document.createElement('button');
      runBtn.className = 'primary';
      runBtn.textContent = '运行';
      runBtn.onclick = () => runCell(c.id);

      const cancelBtn = document.createElement('button');
      cancelBtn.className = 'danger';
      cancelBtn.textContent = '取消';
      cancelBtn.disabled = c.status !== 'running' || !(state.runs || []).some(r => r.target === c.id && r.active);
      cancelBtn.onclick = () => cancelCell(c.id);

      const up = document.createElement('button');
      up.textContent = '↑'; up.title = '上移（不改变含义）';
      up.disabled = state.order.indexOf(c.id) === 0;
      up.onclick = () => moveCell(c.id, -1);

      const down = document.createElement('button');
      down.textContent = '↓'; down.title = '下移（不改变含义）';
      down.disabled = state.order.indexOf(c.id) === state.order.length - 1;
      down.onclick = () => moveCell(c.id, 1);

      const del = document.createElement('button');
      del.className = 'danger'; del.textContent = '删除'; del.title = '删除单元';
      del.onclick = () => deleteCell(c.id);

      row.append(idBadge, name, expr, delay, badge, runBtn, cancelBtn, up, down, del);
      card.appendChild(row);

      const out = document.createElement('div');
      out.className = 'out ' + (c.output ? c.output.status : 'empty');
      out.dataset.testid = 'output:' + c.id;
      if (c.output) {
        if (c.output.status === 'failed') {
          out.textContent = '失败：' + (c.output.error || '未知错误');
        } else if (c.output.value !== undefined && c.output.value !== null) {
          const suffix = c.output.status === 'stale' ? '（旧值，已过期）' : '';
          out.textContent = '= ' + c.output.value + suffix;
        } else {
          out.textContent = '（已过期，无当前输出）';
        }
      } else {
        out.textContent = c.status === 'running' ? '计算中…' : '（无输出）';
      }
      card.appendChild(out);

      // Show direct dependencies recorded for the current output.
      if (c.output && c.output.depVersions) {
        const deps = Object.keys(c.output.depVersions).filter(d => d !== c.id);
        const dep = document.createElement('div');
        dep.className = 'deps';
        dep.textContent = deps.length
          ? '输出来自依赖版本：' + deps.map(d => d + '@v' + c.output.depVersions[d]).join(', ')
          : '无依赖';
        card.appendChild(dep);
      }
      // For running cells, show the closure captured by the live request.
      const liveRun = (state.runs || []).find(r => r.target === c.id && r.active);
      if (liveRun) {
        const live = document.createElement('div');
        live.className = 'deps';
        live.textContent = '本次请求 ' + liveRun.id + ' 绑定闭包：' +
          liveRun.closure.map(id => id + '@v' + (liveRun.snapshot[id] || '?')).join(', ');
        card.appendChild(live);
      }

      if (c.history && c.history.length) {
        const hist = document.createElement('details');
        hist.className = 'hist';
        const sum = document.createElement('summary');
        sum.textContent = '历史结果（' + c.history.length + '）';
        hist.appendChild(sum);
        const table = document.createElement('table');
        table.dataset.testid = 'history:' + c.id;
        table.innerHTML = '<thead><tr><th>时间</th><th>状态</th><th>值</th><th>版本</th><th>说明</th></tr></thead>';
        const tbody = document.createElement('tbody');
        for (const h of [...c.history].reverse()) {
          const tr = document.createElement('tr');
          const v = h.value === undefined || h.value === null ? (h.error || '—') : h.value;
          tr.innerHTML = '<td>' + esc(new Date(h.at).toLocaleTimeString()) + '</td>' +
            '<td class="' + esc(h.status) + '">' + esc(histLabel(h.status)) + '</td>' +
            '<td>' + esc(v) + '</td>' +
            '<td>v' + esc(h.version) + '</td>' +
            '<td>' + esc(h.note || '') + '</td>';
          tbody.appendChild(tr);
        }
        table.appendChild(tbody);
        hist.appendChild(table);
        card.appendChild(hist);
      }

      host.appendChild(card);
    }

    if (focusInfo) {
      const el = host.querySelector('[data-key="' + focusInfo.key + '"]');
      if (el) {
        el.focus();
        if (typeof el.setSelectionRange === 'function') {
          try { el.setSelectionRange(focusInfo.start, focusInfo.end); } catch (_) {}
        }
      }
    }
  }

  function autoGrow(el) {
    el.style.height = 'auto';
    el.style.height = Math.max(28, el.scrollHeight) + 'px';
  }

  function histLabel(s) {
    return { success: '成功', failed: '失败', superseded: '被取代', cancelled: '已取消' }[s] || s;
  }

  function renderReleases() {
    const host = $('#releasePanel');
    host.innerHTML = '';
    for (const b of state.buckets || []) {
      const row = document.createElement('div');
      row.className = 'release';
      const info = document.createElement('div');
      const ready = b.ready || 0, waiting = b.waiting || 0;
      info.innerHTML = '<div><strong>' + esc(b.bucket) + ' ms 桶</strong></div>' +
        '<div class="meta">可释放 ' + ready + ' · 等待中 ' + waiting + '</div>';
      const btn = document.createElement('button');
      btn.dataset.testid = 'release:' + b.bucket;
      btn.textContent = '释放 ' + b.bucket + ' 桶';
      btn.disabled = busy || ready === 0;
      btn.onclick = () => releaseBucket(b.bucket);
      row.append(info, btn);
      host.appendChild(row);
    }
  }

  function renderRuns() {
    const host = $('#runs');
    host.innerHTML = '';
    const live = (state.runs || []);
    if (!live.length) {
      host.innerHTML = '<span class="meta">无进行中的请求。</span>';
      return;
    }
    for (const r of live) {
      const div = document.createElement('div');
      div.className = 'run';
      const flags = [
        r.active ? '等待回复' : '',
        r.cancelled ? '已取消' : (r.outcome === 'cancelled' ? '已取消' : ''),
        r.obsolete ? '已失效（只进历史）' : '',
        !r.active ? ({success: '已成功', failed: '已失败', superseded: '结果已归入历史', cancelled: '已取消'}[r.outcome] || '已完成') : ''
      ].filter(Boolean).join(' · ');
      div.textContent = r.id + ' → ' + r.target + ' @v' + r.targetVersion + '：' + flags +
        '（闭包 ' + r.closure.map(id => id + '@v' + (r.snapshot[id] || '?')).join(',') + '）';
      if (!r.active) {
        const rm = document.createElement('button');
        rm.textContent = '移除';
        rm.title = '从请求列表移除（历史保留）';
        rm.onclick = () => removeRun(r.id);
        div.appendChild(rm);
      }
      host.appendChild(div);
    }
  }

  function renderCycle() {
    const host = $('#cycle');
    host.innerHTML = '';
    if (!cycleReport.current) return;
    const c = cycleReport.current;
    const title = document.createElement('div');
    title.textContent = '执行前发现循环引用，未发送任何计算任务：';
    const path = document.createElement('div');
    path.className = 'path';
    path.dataset.testid = 'cycle-path';
    c.cycle.forEach((id, i) => {
      if (i > 0) {
        const a = document.createElement('span');
        a.className = 'arrow'; a.textContent = '→';
        path.appendChild(a);
      }
      const n = document.createElement('span');
      n.className = 'node'; n.textContent = id;
      path.appendChild(n);
    });
    const detail = document.createElement('div');
    detail.className = 'cycle-detail';
    detail.dataset.testid = 'cycle-message';
    detail.textContent = c.cycle.map(id => id + ' = ' + ((cellById(id) || {}).expr || '?')).join('   ·   ');
    const msg = document.createElement('div');
    msg.textContent = c.message;
    host.append(title, path, detail, msg);
  }

  function showError(err) {
    if (err && err.body && err.body.error && err.body.error.kind === 'cycle') {
      cycleReport.current = err.body.error;
      renderCycle();
      if (err.body.state) { state = err.body.state; renderCells(); renderReleases(); renderRuns(); }
      toast('循环引用：' + err.body.error.cycle.join(' → '));
      return;
    }
    toast(err && err.message ? err.message : String(err));
  }

  // ---------- actions ----------

  function setBusy(v) {
    busy = v;
    $('#addCell').disabled = v; $('#saveBtn').disabled = v; $('#reloadBtn').disabled = v;
  }

  async function refresh() {
    state = await api('/api/state');
    render();
  }

  async function patchCell(id, patch) {
    setBusy(true);
    try {
      const res = await api('/api/cells/' + encodeURIComponent(id), {
        method: 'PATCH', body: JSON.stringify(patch)
      });
      state = res.state;
      // After an expression edit the server state already marks old outputs
      // stale; show that immediately instead of waiting for a reply.
      render();
    } finally { setBusy(false); }
  }

  async function addCell() {
    setBusy(true);
    try {
      const res = await api('/api/cells', { method: 'POST', body: JSON.stringify({ expr: '0', delay: '0' }) });
      state = res.state;
      render();
      const input = document.querySelector('.cell[data-id="' + res.id + '"] .expr');
      if (input) { input.focus(); input.select(); }
    } catch (e) { showError(e); } finally { setBusy(false); }
  }

  async function deleteCell(id) {
    if (!confirm('删除单元 ' + id + '？依赖它的表达式将无法运行。')) return;
    setBusy(true);
    try {
      const res = await api('/api/cells/' + encodeURIComponent(id), { method: 'DELETE' });
      state = res.state; render();
    } catch (e) { showError(e); } finally { setBusy(false); }
  }

  async function moveCell(id, delta) {
    const order = state.order;
    const idx = order.indexOf(id);
    const to = Math.max(0, Math.min(order.length - 1, idx + delta));
    if (to === idx) return;
    setBusy(true);
    try {
      const res = await api('/api/cells/' + encodeURIComponent(id) + '/move', {
        method: 'POST', body: JSON.stringify({ index: to })
      });
      state = res.state; render();
    } catch (e) { showError(e); } finally { setBusy(false); }
  }

  async function runCell(id) {
    setBusy(true);
    try {
      const res = await api('/api/run', { method: 'POST', body: JSON.stringify({ target: id }) });
      state = res.state;
      cycleReport.current = null; // a successful run proves the graph is acyclic
      render();
      toast('已提交请求 ' + res.runId + '（闭包 ' + res.closure.join(',') + '）');
    } catch (e) { showError(e); } finally { setBusy(false); }
  }

  async function cancelCell(id) {
    setBusy(true);
    try {
      const res = await api('/api/cancel', { method: 'POST', body: JSON.stringify({ target: id }) });
      state = res.state; render();
      toast(res.message);
    } catch (e) { showError(e); } finally { setBusy(false); }
  }

  async function removeRun(id) {
    setBusy(true);
    try {
      const res = await api('/api/runs/' + encodeURIComponent(id), { method: 'DELETE' });
      state = res.state; render();
    } catch (e) { showError(e); } finally { setBusy(false); }
  }

  async function releaseBucket(bucket) {
    setBusy(true);
    try {
      const res = await api('/api/release', { method: 'POST', body: JSON.stringify({ bucket }) });
      state = res.state; render();
      toast('释放 ' + bucket + ' 桶：' + (res.released.length ? res.released.length + ' 个回复' : '没有可释放的回复'));
    } catch (e) { showError(e); } finally { setBusy(false); }
  }

  async function save() {
    setBusy(true);
    try {
      const res = await api('/api/save', { method: 'POST', body: '{}' });
      $('#saveNote').textContent = '已保存 → ' + res.path;
      toast('已保存');
      setTimeout(() => { $('#saveNote').textContent = ''; }, 4000);
    } catch (e) { showError(e); } finally { setBusy(false); }
  }

  async function reload() {
    if (!confirm('从保存文件重新载入？进行中的计算不会恢复。')) return;
    setBusy(true);
    try {
      const res = await api('/api/reload', { method: 'POST', body: '{}' });
      state = res.state;
      render();
      toast('已重新载入；运行中状态已丢弃');
    } catch (e) { showError(e); } finally { setBusy(false); }
  }

  $('#addCell').onclick = addCell;
  $('#saveBtn').onclick = save;
  $('#reloadBtn').onclick = reload;

  // Initial load. If the server already has cells, show them. Otherwise a
  // first-time visit gets a tiny seed notebook; a damaged save file is
  // reported instead of silently replaced.
  refresh().then(async () => {
    if (state.cells.length === 0) {
      try {
        const r = await api('/api/seed', { method: 'POST', body: '{}' });
        state = r.state;
        render();
      } catch (e) { showError(e); }
    }
  }).catch(showError);

  window.__notebook = { getState: () => state, refresh, runCell, releaseBucket, patchCell, cancelCell, removeRun, clearCycle: () => { cycleReport.current = null; renderCycle(); } };
})();
