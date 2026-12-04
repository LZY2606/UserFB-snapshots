'use strict';

// 完全本地演示：只调用同源 Go 服务，不依赖任何外部资源。
const $ = (id) => document.getElementById(id);

let lastIssue = null; // {id, token, action, resource}
let refreshTimer = null;

async function api(path, body) {
  const resp = await fetch(path, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body || {}),
  });
  const data = await resp.json().catch(() => ({}));
  if (!resp.ok) {
    const err = new Error(data.message || ('HTTP ' + resp.status));
    err.code = data.code || 'http_error';
    err.status = resp.status;
    throw err;
  }
  return data;
}

async function getJSON(path) {
  const resp = await fetch(path);
  if (!resp.ok) throw new Error('HTTP ' + resp.status);
  return resp.json();
}

function fmt(obj) {
  return JSON.stringify(obj, null, 2);
}

function short(id) {
  return id ? String(id).slice(0, 18) + '…' : '—';
}

/* ---------------- 管理者：发行 / 暂停点 / 时钟 ---------------- */

$('btn-issue').addEventListener('click', async () => {
  const action = $('issue-action').value.trim();
  const resource = $('issue-resource').value.trim();
  try {
    const res = await api('/api/admin/issue', { action, resource });
    lastIssue = res;
    $('issue-box').classList.remove('hidden');
    $('cred-id').textContent = res.id;
    $('raw-token').textContent = res.token;
    $('token-scope').textContent = `${res.action} @ ${res.resource}`;
    $('a-token').value = res.token;
    $('b-token').value = res.token;
    $('a-action').value = res.action;
    $('a-resource').value = res.resource;
    $('b-action').value = res.action;
    $('b-resource').value = res.resource;
    await refresh();
  } catch (e) {
    alert('发行失败：' + e.message);
  }
});

$('btn-copy-token').addEventListener('click', () => {
  if (!lastIssue) return;
  $('a-token').value = lastIssue.token;
  $('b-token').value = lastIssue.token;
});

document.querySelectorAll('.gate-btn').forEach((btn) => {
  btn.addEventListener('click', async () => {
    const path = btn.dataset.action === 'hold'
      ? '/api/admin/gate/hold'
      : '/api/admin/gate/release';
    await api(path, { gate: btn.dataset.gate });
    await refresh();
  });
});

$('btn-advance').addEventListener('click', async () => {
  const millis = Number($('advance-ms').value) || 0;
  try {
    await api('/api/admin/clock/advance', { millis });
    await refresh();
  } catch (e) {
    alert('时钟推进失败：' + e.message);
  }
});

/* ---------------- 两个兑换窗口（按钮永不禁用） ---------------- */

function makeWindow(prefix) {
  return {
    token: () => $(prefix + '-token').value.trim(),
    action: () => $(prefix + '-action').value.trim(),
    resource: () => $(prefix + '-resource').value.trim(),
    request: () => $(prefix + '-request').value.trim(),
    output: $(prefix + '-output'),
    lostReserve: () => $(prefix + '-lost-reserve').checked,
    lostCommit: () => $(prefix + '-lost-commit').checked,
    print(title, obj, ok = true) {
      const line = `[${new Date().toLocaleTimeString()}] ${title}\n${fmt(obj)}`;
      this.output.textContent = (ok ? '' : '⛔ ') + line + '\n\n' + this.output.textContent;
    },
  };
}

const winA = makeWindow('a');
const winB = makeWindow('b');

async function doReserve(win) {
  const payload = {
    token: win.token(),
    action: win.action(),
    resource: win.resource(),
    requestId: win.request(),
    simulateLostReply: win.lostReserve(),
  };
  try {
    const view = await api('/api/reserve', payload);
    win.print('保留成功（reserve）', view);
  } catch (e) {
    if (e.code === 'http_error' || e.message.includes('Failed to fetch')) {
      win.print('保留响应丢失：服务端已执行，但客户端收不到回复；可用同一请求 ID 安全重试',
        { requestId: payload.requestId, note: 'connection closed without response' });
    } else {
      win.print('保留被拒绝（reserve）', { code: e.code, message: e.message }, false);
    }
  }
  await refresh();
}

async function doCommit(win) {
  const payload = {
    token: win.token(),
    requestId: win.request(),
    simulateLostReply: win.lostCommit(),
  };
  try {
    const result = await api('/api/commit', payload);
    win.print('提交成功（commit，已消费并记账）', result);
  } catch (e) {
    if (e.code === 'http_error' || e.message.includes('Failed to fetch')) {
      win.print('提交响应丢失：效果可能已经落账；用同一请求 ID 重试会返回同一结果',
        { requestId: payload.requestId, note: 'connection closed without response' });
    } else {
      win.print('提交被拒绝（commit）', { code: e.code, message: e.message }, false);
    }
  }
  await refresh();
}

// 注意：这里刻意不做任何按钮禁用/防抖。并发点击两个窗口的按钮，
// 能否重复消费完全由服务端串行状态机裁决。
$('window-a').querySelector('.a-reserve').addEventListener('click', () => doReserve(winA));
$('window-a').querySelector('.a-commit').addEventListener('click', () => doCommit(winA));
$('window-b').querySelector('.b-reserve').addEventListener('click', () => doReserve(winB));
$('window-b').querySelector('.b-commit').addEventListener('click', () => doCommit(winB));

/* ---------------- 管理员快照渲染 ---------------- */

async function refresh() {
  try {
    const snap = await getJSON('/api/admin/snapshot');
    $('snap-now').textContent = snap.now;
    $('effect-count').textContent = String(snap.effects);

    const tbody = $('cred-table').querySelector('tbody');
    tbody.innerHTML = '';
    snap.credentials.forEach((c) => {
      const tr = document.createElement('tr');
      tr.innerHTML = `<td><code>${short(c.id)}</code></td><td>${c.action}</td><td>${c.resource}</td>
        <td class="status-${c.status}">${c.status}</td><td>${c.requestId || '—'}</td>
        <td>${c.reservedUntil || '—'}</td><td></td>`;
      const btn = document.createElement('button');
      btn.textContent = c.status === 'revoked' || c.status === 'consumed' ? '已终态' : '撤销';
      btn.disabled = c.status === 'revoked' || c.status === 'consumed';
      btn.addEventListener('click', async () => {
        await api('/api/admin/revoke', { credentialId: c.id, reason: '管理员手动撤销' });
        await refresh();
      });
      tr.lastElementChild.appendChild(btn);
      tbody.appendChild(tr);
    });

    const ledger = $('ledger-table').querySelector('tbody');
    ledger.innerHTML = '';
    snap.ledger.forEach((e) => {
      const tr = document.createElement('tr');
      tr.innerHTML = `<td>${e.seq}</td><td><code>${short(e.credentialId)}</code></td>
        <td>${e.requestId}</td><td>${e.action}</td><td>${e.resource}</td><td>${e.at}</td>`;
      ledger.appendChild(tr);
    });

    if (Array.isArray(snap.log) && snap.log.length) {
      $('server-log').textContent = snap.log
        .map((e) => `${e.event} ${fmt(e.fields)}`)
        .join('\n');
    } else {
      $('server-log').textContent = '（真实时钟模式下日志以 JSON 行输出在服务端终端 stderr，且不含原凭证）';
    }
    return snap;
  } catch (e) {
    $('server-log').textContent = '快照读取失败：' + e.message;
    return null;
  }
}

$('btn-refresh').addEventListener('click', refresh);
$('auto-refresh').addEventListener('change', (e) => {
  if (e.target.checked) {
    refreshTimer = setInterval(refresh, 1000);
  } else {
    clearInterval(refreshTimer);
  }
});
refreshTimer = setInterval(refresh, 1000);

/* ---------------- 场景脚本 ---------------- */

const scenarioLog = $('scenario-log');
function logStep(text, level = 'info') {
  const li = document.createElement('li');
  li.className = level;
  li.textContent = text;
  scenarioLog.prepend(li);
}
function assert(cond, text) {
  logStep((cond ? '✓ ' : '✗ 断言失败：') + text, cond ? 'pass' : 'fail');
  if (!cond) throw new Error(text);
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function freshCredential(action = 'read', resource = 'doc-42') {
  const res = await api('/api/admin/issue', { action, resource });
  lastIssue = res;
  $('a-token').value = $('b-token').value = res.token;
  $('a-action').value = $('b-action').value = res.action;
  $('a-resource').value = $('b-resource').value = res.resource;
  return res;
}

const scenarios = {
  // normal 组：两个不同请求并发保留，至多一个成功
  async concurrent() {
    const iss = await freshCredential();
    await api('/api/admin/gate/hold', { gate: 'reserve' });
    const p1 = api('/api/reserve', { token: iss.token, action: iss.action, resource: iss.resource, requestId: 'r1' })
      .then((v) => ({ ok: true, v })).catch((e) => ({ ok: false, e }));
    const p2 = api('/api/reserve', { token: iss.token, action: iss.action, resource: iss.resource, requestId: 'r2' })
      .then((v) => ({ ok: true, v })).catch((e) => ({ ok: false, e }));
    await sleep(400);
    const snap = await refresh();
    assert(snap.gates.reserve.blocked === 2, `两个请求都阻塞在 reserve 暂停点（blocked=${snap.gates.reserve.blocked}）`);
    await api('/api/admin/gate/release', { gate: 'reserve' });
    const [r1, r2] = await Promise.all([p1, p2]);
    const successes = [r1, r2].filter((r) => r.ok).length;
    const conflicts = [r1, r2].filter((r) => !r.ok && r.e.code === 'reservation_conflict').length;
    assert(successes === 1 && conflicts === 1, `并发保留恰好 1 成功 / 1 冲突（成功=${successes} 冲突=${conflicts}）`);
    const after = await refresh();
    assert(after.effects === 0, '保留阶段效果账本仍为 0');
  },

  // counterexample 组：撤销先于提交，操作不得产生效果
  async revokeFirst() {
    const iss = await freshCredential();
    await api('/api/reserve', { token: iss.token, action: iss.action, resource: iss.resource, requestId: 'r1' });
    await api('/api/admin/gate/hold', { gate: 'commit' });
    const commit = api('/api/commit', { token: iss.token, requestId: 'r1' })
      .then((v) => ({ ok: true, v })).catch((e) => ({ ok: false, e }));
    await sleep(300);
    await api('/api/admin/revoke', { credentialId: iss.id, reason: '演示：撤销先于提交' });
    logStep('撤销已在提交被挂起期间落库', 'info');
    await api('/api/admin/gate/release', { gate: 'commit' });
    const r = await commit;
    assert(!r.ok && r.e.code === 'credential_revoked', `挂起的提交被拒绝（code=${r.ok ? 'n/a' : r.e.code}）`);
    const snap = await refresh();
    assert(snap.effects === 0, '效果账本为 0：撤销先于提交，无任何操作效果');
  },

  // normal 组：提交先于撤销，已完成结果保留
  async commitFirst() {
    const iss = await freshCredential();
    await api('/api/reserve', { token: iss.token, action: iss.action, resource: iss.resource, requestId: 'r1' });
    const result = await api('/api/commit', { token: iss.token, requestId: 'r1' });
    await api('/api/admin/revoke', { credentialId: iss.id, reason: '演示：迟到的撤销' });
    const retry = await api('/api/commit', { token: iss.token, requestId: 'r1' });
    assert(retry.effectSeq === result.effectSeq, `同请求重试仍返回原结果（effectSeq=${retry.effectSeq}）`);
    const snap = await refresh();
    assert(snap.effects === 1, '提交先于撤销：效果计数保持 1，凭证状态为 consumed');
  },

  // recovery 组：响应丢失后同请求重试，返回同一结果且不重复记账
  async lostResponse() {
    const iss = await freshCredential();
    await api('/api/reserve', { token: iss.token, action: iss.action, resource: iss.resource, requestId: 'r1' });
    let lost = null;
    try {
      await api('/api/commit', { token: iss.token, requestId: 'r1', simulateLostReply: true });
    } catch (e) {
      lost = e;
    }
    assert(lost !== null, '服务端关闭连接模拟响应丢失，客户端收到网络错误');
    const retry = await api('/api/commit', { token: iss.token, requestId: 'r1' });
    assert(retry.requestId === 'r1' && retry.effectSeq === 1, `重试返回原结果（effectSeq=${retry.effectSeq}）`);
    const snap = await refresh();
    assert(snap.effects === 1, '效果计数仍为 1：重试没有产生第二条账本');
  },

  // recovery 组：保留超时释放，旧请求迟到完成不能占用新保留
  async ttl() {
    const iss = await freshCredential();
    await api('/api/reserve', { token: iss.token, action: iss.action, resource: iss.resource, requestId: 'r-old' });
    await api('/api/admin/clock/advance', { millis: 31000 });
    logStep('假时钟推进 31s，超过保留 TTL(30s)', 'info');
    await api('/api/reserve', { token: iss.token, action: iss.action, resource: iss.resource, requestId: 'r-new' });
    let oldErr = null;
    try {
      await api('/api/commit', { token: iss.token, requestId: 'r-old' });
    } catch (e) { oldErr = e; }
    assert(oldErr && oldErr.code === 'reservation_lost', `旧请求迟到提交被拒绝（code=${oldErr ? oldErr.code : 'n/a'}）`);
    await api('/api/commit', { token: iss.token, requestId: 'r-new' });
    const snap = await refresh();
    assert(snap.effects === 1, '新保留正常提交，效果总数恰好为 1');
  },

  // 安全性质：错误回复不透露凭证之外的资源细节
  async errorLeak() {
    await freshCredential('read', 'doc-42');
    let e1 = null;
    try {
      await api('/api/reserve', { token: 'oct1_does-not-exist', action: 'read', resource: 'doc-secret', requestId: 'x1' });
    } catch (e) { e1 = e; }
    assert(e1 && e1.code === 'invalid_credential', '未知凭证返回统一的 invalid_credential');
    assert(!e1.message.includes('doc-secret'), '错误文案不含请求的资源标识 doc-secret');
    let e2 = null;
    try {
      await api('/api/reserve', { token: lastIssue.token, action: 'delete', resource: 'doc-42', requestId: 'x2' });
    } catch (e) { e2 = e; }
    assert(e2 && e2.code === 'not_authorized', '动作越权返回 not_authorized，且不回显真实授权范围');
    assert(!e2.message.includes('doc-42'), '越权错误文案不泄露资源细节');
  },
};

document.querySelectorAll('.scenario').forEach((btn) => {
  btn.addEventListener('click', async () => {
    const name = btn.dataset.scenario;
    logStep('▶ 开始场景：' + btn.textContent, 'info');
    try {
      await scenarios[name]();
      logStep('■ 场景通过：' + name, 'pass');
    } catch (e) {
      logStep('■ 场景失败：' + (e.message || e), 'fail');
    }
  });
});

/* ---------------- 启动：读取服务模式 ---------------- */

(async function init() {
  try {
    const health = await getJSON('/api/healthz');
    const banner = $('mode-banner');
    if (health.mode === 'controlled') {
      banner.textContent = '可控时钟模式（-controlled）：暂停点与假时钟可用，推荐用于场景脚本';
      banner.className = 'banner controlled';
    } else {
      banner.textContent = '真实时钟模式：暂停点可用；TTL 超时场景请改用 -controlled 启动';
      banner.className = 'banner real';
    }
  } catch {
    $('mode-banner').textContent = '无法连接服务端';
  }
  refresh();
})();
