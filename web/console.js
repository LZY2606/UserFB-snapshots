(() => {
  'use strict';

  const $ = (id) => document.getElementById(id);
  let snapshot = null;
  let validSession = false;
  let pollTimer = null;
  let retryCueID = null;
  let toastTimer = null;

  const kindLabel = {light: '灯光', curtain: '幕布'};
  const statusLabel = {confirmed: '已确认', unknown: '不确定'};

  function toast(message, kind = 'info') {
    const el = $('toast');
    el.textContent = message;
    el.className = 'toast toast-' + kind;
    el.hidden = false;
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => { el.hidden = true; }, 4200);
  }

  function escapeHTML(value) {
    return String(value == null ? '' : value)
      .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;').replace(/'/g, '&#39;');
  }

  function timeOf(iso) {
    if (!iso) return '';
    const d = new Date(iso);
    if (Number.isNaN(d.getTime())) return iso;
    return d.toLocaleTimeString('zh-CN', {hour12: false});
  }

  function shortRequest(id) {
    return id || '';
  }

  function isMe(sessionOperator) {
    return validSession && snapshot && snapshot.controller === sessionOperator;
  }

  function render() {
    if (!snapshot) return;
    const controlled = validSession && snapshot.controller !== '';
    const myOperator = operatorName();

    // Control strip
    const pill = $('controlPill');
    if (snapshot.controller) {
      pill.textContent = controlled ? `${snapshot.controller} 主控中` : `主控：${snapshot.controller}`;
      pill.className = 'pill ' + (controlled ? 'pill-live' : 'pill-busy');
    } else {
      pill.textContent = '无主控';
      pill.className = 'pill pill-idle';
    }
    $('joinBtn').disabled = snapshot.controller !== '';
    $('takeoverBtn').disabled = false;
    $('releaseBtn').disabled = !controlled;

    // Position
    const pos = snapshot.position;
    $('positionText').textContent = pos.cue_id
      ? `${pos.index + 1} / ${pos.total} · ${pos.cue_id} ${pos.title}`
      : `${pos.total} 条提示`;
    $('backBtn').disabled = !controlled;
    $('forwardBtn').disabled = !controlled;

    // Cue list
    const list = $('cueList');
    list.innerHTML = '';
    for (const cue of snapshot.cues) {
      const row = document.createElement('article');
      row.className = 'cue-row';
      if (cue.armed) row.classList.add('cue-armed');
      if (cue.unknown) row.classList.add('cue-unknown');
      if (pos.cue_id === cue.id) row.classList.add('cue-current');

      const receipt = cue.last_receipt;
      const tags = [];
      if (cue.armed) tags.push('<span class="tag tag-armed">待命</span>');
      if (pos.cue_id === cue.id) tags.push('<span class="tag tag-current">展示位</span>');
      if (cue.unknown) tags.push('<span class="tag tag-unknown">效果不确定</span>');
      if (receipt && receipt.status === 'confirmed') tags.push('<span class="tag tag-ok">最近已执行</span>');

      row.innerHTML = `
        <div class="cue-seq">${String(cue.seq).padStart(2, '0')}</div>
        <div class="cue-main">
          <div class="cue-title-line">
            <strong class="cue-title">${escapeHTML(cue.title)}</strong>
            <span class="kind kind-${escapeHTML(cue.kind)}">${escapeHTML(kindLabel[cue.kind] || cue.kind)}</span>
            <span class="rev">rev ${cue.revision}</span>
          </div>
          <p class="cue-detail">${escapeHTML(cue.detail)}</p>
          <div class="tag-line">${tags.join('')}</div>
          ${receipt ? `<p class="cue-receipt">最近收据 <code>${escapeHTML(shortRequest(receipt.request_id))}</code> · ${escapeHTML(statusLabel[receipt.status] || receipt.status)} · ${escapeHTML(receipt.operator)}</p>` : ''}
        </div>
        <div class="cue-actions">
          <button class="btn btn-small btn-standby" data-action="standby" data-cue="${escapeHTML(cue.id)}" data-rev="${cue.revision}" ${controlled ? '' : 'disabled'}>待命</button>
          <button class="btn btn-small" data-action="edit" data-cue="${escapeHTML(cue.id)}" ${controlled ? '' : 'disabled'}>修改</button>
          ${cue.unknown ? `<button class="btn btn-small btn-warn" data-action="retry" data-cue="${escapeHTML(cue.id)}" ${controlled ? '' : 'disabled'}>明确重试</button>` : ''}
        </div>`;
      list.appendChild(row);
    }

    renderStandby(controlled);
    renderReceipts();
    renderEvents();
    $('simReply').value = snapshot.sim_next_reply;
    $('simReply').disabled = !controlled;
  }

  function renderStandby(controlled) {
    const box = $('standbyBox');
    const badge = $('standbyBadge');
    const s = snapshot.standby;
    if (!s) {
      badge.textContent = '未待命';
      badge.className = 'badge';
      box.className = 'standby-box standby-empty';
      box.innerHTML = '<p class="standby-title">尚未待命</p><p class="standby-meta">在提示表中选择一条提示并点击“待命”。</p>';
      $('goBtn').disabled = true;
      return;
    }
    const mine = controlled && snapshot.controller === s.operator;
    badge.textContent = mine ? '待命中' : '他人待命';
    badge.className = 'badge ' + (mine ? 'badge-armed' : 'badge-stale');
    box.className = 'standby-box ' + (mine ? 'standby-live' : 'standby-stale');
    box.innerHTML = `
      <p class="standby-title">${escapeHTML(s.cue_id)} · ${escapeHTML(s.title)}</p>
      <p class="standby-meta">rev ${s.revision} · 待命人 ${escapeHTML(s.operator)} · 控制期 ${s.epoch}</p>`;
    $('goBtn').disabled = !mine;
  }

  function renderReceipts() {
    const list = $('receiptList');
    const receipts = [...snapshot.receipts].reverse();
    $('receiptCount').textContent = String(receipts.length);
    if (!receipts.length) {
      list.innerHTML = '<p class="empty">尚无执行收据</p>';
      return;
    }
    list.innerHTML = receipts.map((r) => `
      <article class="receipt receipt-${r.status}">
        <div class="receipt-top">
          <code>${escapeHTML(r.request_id)}</code>
          <span class="status status-${r.status}">${escapeHTML(statusLabel[r.status] || r.status)}</span>
        </div>
        <p class="receipt-title">${escapeHTML(r.cue_id)} · ${escapeHTML(r.cue_title)} <span class="rev">rev ${r.cue_revision}</span></p>
        <p class="receipt-meta">${escapeHTML(timeOf(r.at))} · ${escapeHTML(r.operator)}${r.previous_request_id ? ` · 重试自 ${escapeHTML(r.previous_request_id)}` : ''}</p>
        ${r.reason ? `<p class="receipt-reason">原因：${escapeHTML(r.reason)}</p>` : ''}
      </article>`).join('');
  }

  function renderEvents() {
    const list = $('eventList');
    const events = [...snapshot.events].slice(-24).reverse();
    if (!events.length) {
      list.innerHTML = '<p class="empty">暂无操作记录</p>';
      return;
    }
    list.innerHTML = events.map((e) => `
      <article class="event">
        <span class="event-time">${escapeHTML(timeOf(e.at))}</span>
        <span class="event-kind kind-${escapeHTML(e.kind)}">${escapeHTML(e.kind)}</span>
        <span class="event-msg">${escapeHTML(e.message)}</span>
      </article>`).join('');
  }

  async function refresh() {
    try {
      const payload = await stageApi('/api/state', {token: token()});
      snapshot = payload.snapshot;
      validSession = Boolean(payload.session && payload.session.valid);
      render();
    } catch (err) {
      toast(err.message, 'error');
    }
  }

  function schedulePoll() {
    clearInterval(pollTimer);
    pollTimer = setInterval(async () => {
      if (!document.hidden) {
        await refresh();
      }
    }, 2000);
    document.addEventListener('visibilitychange', () => {
      if (!document.hidden) refresh();
    });
  }

  async function doJoin() {
    const name = $('operator').value.trim();
    if (!name) { toast('请填写操作员姓名', 'error'); return; }
    try {
      const payload = await stageApi('/api/join', {method: 'POST', body: {operator: name}});
      setToken(payload.session.token);
      setOperatorName(payload.session.operator);
      snapshot = payload.snapshot;
      validSession = true;
      render();
      toast(`已作为主控接入：${name}`, 'ok');
    } catch (err) {
      toast(err.message, 'error');
      await refresh();
    }
  }

  async function doTakeover() {
    const name = $('operator').value.trim();
    if (!name) { toast('请填写接替人员姓名', 'error'); return; }
    try {
      const payload = await stageApi('/api/takeover', {method: 'POST', body: {operator: name}});
      setToken(payload.session.token);
      setOperatorName(payload.session.operator);
      snapshot = payload.snapshot;
      validSession = true;
      render();
      toast(`已接管控制：${name}。旧窗口的 GO 已失效，请重新待命。`, 'ok');
    } catch (err) {
      toast(err.message, 'error');
      await refresh();
    }
  }

  async function doRelease() {
    try {
      const payload = await stageApi('/api/release', {method: 'POST', token: token()});
      setToken('');
      snapshot = payload.snapshot;
      validSession = false;
      render();
      toast('已释放控制', 'ok');
    } catch (err) {
      toast(err.message, 'error');
      await refresh();
    }
  }

  async function doStandby(cueID, revision) {
    try {
      const payload = await stageApi('/api/standby', {method: 'POST', token: token(), body: {cue_id: cueID, revision}});
      snapshot = payload.snapshot;
      render();
      toast(`已待命 ${cueID}（rev ${revision}）`, 'ok');
    } catch (err) {
      if (err.snapshot) snapshot = err.snapshot;
      render();
      toast(err.message, 'error');
    }
  }

  async function doGo() {
    if (!snapshot || !snapshot.standby) return;
    const cueID = snapshot.standby.cue_id;
    try {
      const payload = await stageApi('/api/go', {method: 'POST', token: token(), body: {cue_id: cueID}});
      snapshot = payload.snapshot;
      render();
      const r = payload.receipt;
      if (r && r.status === 'unknown') {
        toast(`GO ${cueID}：设备回复失联，效果记为不确定。普通 GO 不会重发。`, 'warn');
      } else {
        toast(`GO ${cueID}：设备回执确认 · ${r.request_id}`, 'ok');
      }
    } catch (err) {
      if (err.snapshot) snapshot = err.snapshot;
      render();
      toast(err.message, err.code === 'effect_unknown' ? 'warn' : 'error');
    }
  }

  function openRetry(cueID) {
    retryCueID = cueID;
    const cue = snapshot && snapshot.cues.find((c) => c.id === cueID);
    const receipt = cue && cue.last_receipt;
    $('retryContext').textContent = receipt
      ? `提示 ${cueID} 的上一请求 ${receipt.request_id} 回复失联，效果不确定。`
      : `提示 ${cueID}`;
    $('retryReason').value = '';
    $('retryDialog').showModal();
    $('retryReason').focus();
  }

  async function submitRetry() {
    if (!retryCueID) return;
    const reason = $('retryReason').value.trim();
    if (!reason) { toast('明确重试必须填写原因', 'error'); return; }
    try {
      const payload = await stageApi('/api/retry', {method: 'POST', token: token(), body: {cue_id: retryCueID, reason}});
      snapshot = payload.snapshot;
      render();
      $('retryDialog').close();
      const r = payload.receipt;
      if (r && r.status === 'unknown') {
        toast(`重试 ${retryCueID}（新请求 ${r.request_id}）回复仍失联，效果保持不确定。`, 'warn');
      } else {
        toast(`重试 ${retryCueID}：新请求 ${r.request_id} 已确认。`, 'ok');
      }
    } catch (err) {
      if (err.snapshot) snapshot = err.snapshot;
      render();
      toast(err.message, 'error');
    }
  }

  async function editCue(cueID) {
    const cue = snapshot && snapshot.cues.find((c) => c.id === cueID);
    if (!cue) return;
    const title = prompt(`修改 ${cueID} 的标题（rev ${cue.revision}）`, cue.title);
    if (title === null) return;
    const detail = prompt(`修改 ${cueID} 的操作内容`, cue.detail);
    if (detail === null) return;
    try {
      const payload = await stageApi('/api/edit', {
        method: 'POST',
        token: token(),
        body: {cue_id: cueID, patch: {title, detail}},
      });
      snapshot = payload.snapshot;
      render();
      toast(`已保存 ${cueID} 的修改，版本升至 rev ${snapshot.cues.find((c) => c.id === cueID).revision}；原待命已取消。`, 'ok');
    } catch (err) {
      if (err.snapshot) snapshot = err.snapshot;
      render();
      toast(err.message, 'error');
    }
  }

  async function rehearse(direction) {
    try {
      const payload = await stageApi(`/api/rehearsal/${direction}`, {method: 'POST', token: token()});
      snapshot = payload.snapshot;
      render();
      toast(`展示位置：${snapshot.position.cue_id || '—'}（已执行效果保持不变）`, 'ok');
    } catch (err) {
      toast(err.message, 'error');
    }
  }

  async function setSimDevice() {
    try {
      const payload = await stageApi('/api/sim-device', {method: 'POST', token: token(), body: {next_reply: $('simReply').value}});
      snapshot = payload.snapshot;
      render();
      toast('模拟设备回复已更新', 'ok');
    } catch (err) {
      toast(err.message, 'error');
    }
  }

  function wire() {
    $('joinBtn').addEventListener('click', doJoin);
    $('takeoverBtn').addEventListener('click', doTakeover);
    $('releaseBtn').addEventListener('click', doRelease);
    $('goBtn').addEventListener('click', doGo);
    $('backBtn').addEventListener('click', () => rehearse('back'));
    $('forwardBtn').addEventListener('click', () => rehearse('forward'));
    $('simReply').addEventListener('change', setSimDevice);
    $('cueList').addEventListener('click', (e) => {
      const btn = e.target.closest('button[data-action]');
      if (!btn) return;
      const cueID = btn.dataset.cue;
      const action = btn.dataset.action;
      if (action === 'standby') doStandby(cueID, Number(btn.dataset.rev));
      else if (action === 'edit') editCue(cueID);
      else if (action === 'retry') openRetry(cueID);
    });
    $('retryForm').addEventListener('submit', (e) => {
      e.preventDefault();
      submitRetry();
    });
    $('retryCancel').addEventListener('click', () => $('retryDialog').close());
  }

  window.addEventListener('DOMContentLoaded', async () => {
    $('operator').value = operatorName();
    wire();
    await refresh();
    schedulePoll();
  });
})();
