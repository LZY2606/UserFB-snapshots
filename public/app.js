// 浏览器控制台：只用标准能力（fetch + DOM），轮询宿主快照并渲染。
const $ = (id) => document.getElementById(id);

async function api(path, body) {
  const res = await fetch(path, {
    method: 'POST',
    headers: {'content-type': 'application/json'},
    body: JSON.stringify(body || {})
  });
  const data = await res.json().catch(() => ({ok: false, reason: 'bad-json'}));
  if (!res.ok || data.ok === false) {
    toast(`${path} 失败：${data.reason || res.status}`, 'bad');
    throw Object.assign(new Error(data.reason || 'request failed'), {data});
  }
  return data;
}

function toast(text, kind = '') {
  const el = document.createElement('div');
  el.className = `toast-item ${kind}`;
  el.textContent = text;
  $('toast').appendChild(el);
  setTimeout(() => el.remove(), 5000);
}

function esc(s) {
  return String(s).replace(/[&<>"]/g, (ch) => ({'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;'}[ch]));
}

function render(state) {
  $('activeGen').textContent = state.activeGeneration;
  $('activeVer').textContent = `版本 ${state.activeVersion ?? '-'}`;
  const phase = $('phaseBadge');
  phase.textContent = `phase: ${state.phase}${state.paused ? '（已暂停接单）' : ''}`;
  phase.className = 'badge ' + (state.phase === 'idle' && !state.paused ? 'idle' : 'busy');

  const cb = $('candidateBadge');
  if (state.candidate) {
    cb.style.display = '';
    cb.textContent = `候选 gen=${state.candidate.generation} ${state.candidate.version} (${state.candidate.state})`;
  } else {
    cb.style.display = 'none';
  }

  // 活动调用
  const calls = state.activeCalls;
  $('callsBody').innerHTML = calls.length === 0
    ? '<tr><td colspan="5" class="empty">无活动调用</td></tr>'
    : calls.map((c) => `
      <tr>
        <td>${esc(c.callId)}</td>
        <td class="gen-tag">${c.generation}</td>
        <td>${c.ageMs} ms</td>
        <td class="wrap">${esc(JSON.stringify(c.input))}</td>
        <td><button class="warn" data-release="${esc(c.callId)}" type="button">手动释放</button></td>
      </tr>`).join('');

  // 资源台账
  const rows = [];
  for (const t of state.resources.timers) {
    rows.push(`<tr><td>定时器</td><td>${esc(t.id)}</td><td class="gen-tag">${t.generation}</td><td>每 ${t.intervalMs} ms</td></tr>`);
  }
  for (const e of state.resources.subscriptions) {
    rows.push(`<tr><td>事件订阅</td><td>${esc(e.id)}</td><td class="gen-tag">${e.generation}</td><td>${esc(e.eventName)}</td></tr>`);
  }
  for (const c of state.resources.commands) {
    rows.push(`<tr><td>文档命令（已发布）</td><td>${esc(c.name)}</td><td class="gen-tag">${c.generation}</td><td>可被界面调用</td></tr>`);
  }
  $('resourcesBody').innerHTML = rows.length === 0
    ? '<tr><td colspan="4" class="empty">当前代次暂无资源</td></tr>'
    : rows.join('');

  // 槽位
  $('slotsBody').innerHTML = state.slots.map((s) => `
    <tr>
      <td class="gen-tag">${s.generation}</td>
      <td>${esc(s.version ?? '-')}</td>
      <td>${esc(s.state)}</td>
      <td>${s.delivered.timers}</td>
      <td>${s.delivered.events}</td>
      <td>${s.stagedCommands.length ? esc(s.stagedCommands.join(', ')) : '<span class="empty">无</span>'}</td>
    </tr>`).join('');

  // 日志
  $('logBox').innerHTML = state.logs.map((l) =>
    `<div><span class="t">${esc(l.at.slice(11, 19))}</span> ${esc(l.line)}</div>`).join('');
  $('logBox').scrollTop = $('logBox').scrollHeight;

  // 升级中禁用开始按钮
  $('upgradeBtn').disabled = state.phase !== 'idle';
  $('cancelBtn').disabled = state.phase === 'idle';
}

async function refresh() {
  try {
    const {state} = await fetch('/api/state').then((r) => r.json());
    render(state);
  } catch { /* 网络抖动时下个轮询周期恢复 */ }
}

$('refreshBtn').addEventListener('click', refresh);

$('invokeBtn').addEventListener('click', async () => {
  try {
    const r = await api('/api/invoke', {value: Number($('invokeValue').value), holdMs: Number($('invokeHold').value)});
    toast(`调用 ${r.callId}（gen=${r.generation}）输出 = ${r.output}`, 'good');
  } catch { /* api 已提示 */ }
  refresh();
});

$('invokeAsyncBtn').addEventListener('click', async () => {
  try {
    const r = await api('/api/invoke-async', {value: Number($('invokeValue').value), holdMs: 20000});
    toast(`已发起活动调用 ${r.callId}，升级会等待它，可用“手动释放”结束`, 'good');
  } catch { /* ignore */ }
  refresh();
});

$('callsBody').addEventListener('click', async (ev) => {
  const id = ev.target.dataset.release;
  if (!id) return;
  const r = await api('/api/release', {callId: id});
  toast(r.ok ? `已请求释放 ${id}` : `释放失败：${id} 不存在`, r.ok ? 'good' : 'bad');
  refresh();
});

$('upgradeBtn').addEventListener('click', async () => {
  const body = {
    target: $('upgradeTarget').value,
    timeoutMs: Number($('upgradeTimeout').value),
    failMigration: $('failMigration').checked
  };
  try {
    const r = await api('/api/upgrade', body);
    if (r.ok) toast(`交接成功：gen ${r.fromGeneration} → ${r.toGeneration}，版本 ${r.activeVersion}`, 'good');
    else toast(`升级未生效（${r.reason}）：${r.detail || ''}，活动仍是 gen=${r.activeGeneration} ${r.activeVersion}`, 'bad');
  } catch { /* ignore */ }
  $('failMigration').checked = false;
  refresh();
});

$('cancelBtn').addEventListener('click', async () => {
  const r = await api('/api/cancel-upgrade', {});
  toast(r.ok ? '已取消升级，旧调用继续运行' : `取消失败：${r.reason}`, r.ok ? 'good' : 'bad');
  refresh();
});

$('eventBtn').addEventListener('click', async () => {
  const r = await api('/api/event', {eventName: 'document:saved'});
  toast(`事件已投递给 ${r.delivered} 个活动代次订阅`, r.delivered ? 'good' : '');
});

$('commandBtn').addEventListener('click', async () => {
  try {
    const r = await api('/api/command', {name: 'extension.ping'});
    if (r.ok) toast(`命令返回：${JSON.stringify(r.result)}`, 'good');
    else toast(`命令调用失败：${r.reason}`, 'bad');
  } catch { /* ignore */ }
});

$('lateTimerBtn').addEventListener('click', async () => {
  const r = await api('/api/late-timer', {});
  toast(`迟到定时器裁决：${r.verdict}（delivered 才会投递，ignored-stale 表示被代次守卫丢弃）`,
    r.verdict === 'delivered' ? 'bad' : 'good');
  refresh();
});

refresh();
setInterval(refresh, 700);
