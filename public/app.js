// 浏览器控制台：轮询服务器状态，展示会话账本与打印机独立计数的对照。
let selectedId = null;

const PHASE = {
  created: '待开始',
  fronts: '正在送正面',
  'await-flip': '等待人工翻纸',
  backs: '正在送背面',
  done: '已完成',
  cancelled: '已取消',
};
const STATUS = {
  pending: '未发送',
  sent: '已发送待确认',
  confirmed: '已确认',
  uncertain: '不确定(断连)',
  discarded: '已丢弃',
};
const SIDE = { front: '正面', back: '反面' };
const LEDGER = {
  started: '会话开始',
  sent: '发送纸面',
  acked: '收到确认',
  'ack-ignored': '回执被忽略',
  'await-flip': '正面完毕，等待人工翻纸',
  flipped: '操作者确认已翻纸',
  done: '全部完成',
  disconnected: '断连',
  reconnected: '重连(不自动重发)',
  uncertain: '标记不确定',
  'resolved-printed': '用户裁定: 已打印',
  'reprint-requested': '用户裁定: 需要重印',
  cancelled: '会话取消(仅丢弃未发送面)',
};
const REASON = {
  duplicate: '重复确认',
  'stale-attempt': '旧尝试迟到',
  'not-awaiting': '非在途纸面',
  'wrong-session': '其它会话',
  'unknown-side': '未知纸面',
};

async function api(path, opts) {
  const res = await fetch(path, opts);
  const data = await res.json();
  if (!res.ok) alert(data.error || res.statusText);
  return data;
}
const post = (path, body) =>
  api(path, { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify(body || {}) });

async function refresh() {
  const state = await api('/api/state');
  renderPrinter(state.printer);
  renderSessionList(state.sessions);
  if (selectedId) {
    const detail = await api('/api/sessions/' + encodeURIComponent(selectedId));
    if (!detail.error) renderSession(detail, state.printer);
  }
}

function renderPrinter(p) {
  const el = document.getElementById('printer-status');
  el.innerHTML =
    `链路: <b class="${p.online ? 'ok' : 'warn'}">${p.online ? '已连接' : '已断连'}</b> ` +
    `| 状态: ${p.paused ? '已暂停' : '就绪'} ` +
    `| 待打印作业: ${p.heldCount} | 暂扣回执: ${p.pendingAcks.length} ` +
    `| <b>打印机纸面计数: ${p.printedCount}</b>`;
  document.querySelector('[data-p="lose-acks"]').textContent = `丢失回执: ${p.loseAcks ? '开' : '关'}`;
  document.querySelector('[data-p="lose-acks"]').classList.toggle('on', p.loseAcks);
  document.querySelector('[data-p="hold-acks"]').textContent = `暂扣回执: ${p.holdAcks ? '开' : '关'}`;
  document.querySelector('[data-p="hold-acks"]').classList.toggle('on', p.holdAcks);
  const jobs = p.printedJobs
    .map(
      (j, i) =>
        `<tr><td>${i + 1}</td><td>${j.sheet}/${SIDE[j.side]}</td><td>第${j.attempt}次</td>` +
        `<td><button data-emit='${JSON.stringify(j)}'>重发此回执</button></td></tr>`
    )
    .join('');
  document.getElementById('printer-jobs').innerHTML = p.printedJobs.length
    ? `<table><tr><th>#</th><th>纸面</th><th>尝试</th><th>演示重复/迟到回执</th></tr>${jobs}</table>`
    : '<span class="hint">尚未打印任何纸面</span>';
}

function renderSessionList(sessions) {
  const ul = document.getElementById('session-list');
  ul.innerHTML = sessions
    .map(
      (s) =>
        `<li data-id="${s.id}" class="${s.id === selectedId ? 'sel' : ''}">` +
        `${s.id} [${s.sheets.join(',')}] — ${PHASE[s.phase]}</li>`
    )
    .join('');
  ul.querySelectorAll('li').forEach((li) => {
    li.onclick = () => {
      selectedId = li.dataset.id;
      refresh();
    };
  });
}

function renderSession(s, printer) {
  const el = document.getElementById('session-detail');
  const rows = s.order
    .map((k) => {
      const d = s.sides[k];
      let action = '';
      if (d.status === 'uncertain') {
        action =
          `<button data-resolve="printed" data-sheet="${d.sheet}" data-side="${d.side}">已打印</button>` +
          `<button data-resolve="reprint" data-sheet="${d.sheet}" data-side="${d.side}">需要重印</button>`;
      }
      const cur = s.current === k ? ' ▶' : '';
      return (
        `<tr><td>${d.sheet}</td><td>${SIDE[d.side]}</td>` +
        `<td><span class="badge st-${d.status}">${STATUS[d.status]}</span>${cur}</td>` +
        `<td>${d.attempts}</td><td>${action}</td></tr>`
      );
    })
    .join('');

  const ledgerRows = [...s.ledger]
    .reverse()
    .map((e) => {
      let what = LEDGER[e.type] || e.type;
      if (e.type === 'ack-ignored') what += `(${REASON[e.reason] || e.reason})`;
      const where = e.sheet ? ` ${e.sheet}/${SIDE[e.side]}` : '';
      const att = e.attempt ? ` 第${e.attempt}次` : '';
      return `<tr><td>${e.seq}</td><td>${what}${where}${att}</td><td>${e.at.slice(11, 19)}</td></tr>`;
    })
    .join('');

  const sent = s.ledger.filter((e) => e.type === 'sent').length;
  const acked = s.ledger.filter((e) => e.type === 'acked').length;
  const resolved = s.ledger.filter((e) => e.type === 'resolved-printed').length;

  el.innerHTML =
    `<div>会话 <b>${s.id}</b> | 阶段: <span class="phase">${PHASE[s.phase]}</span> | ` +
    `链路: ${s.linkOnline ? '已连接' : '<b class="warn">已断连</b>'}</div>` +
    `<div class="btns">` +
    (s.phase === 'created' ? `<button data-act="start">开始(送全部正面)</button>` : '') +
    (s.phase === 'await-flip' ? `<button data-act="flip">操作者确认已翻纸(送背面)</button>` : '') +
    (s.phase === 'fronts' || s.phase === 'backs' ? `<button data-act="continue">继续发送</button>` : '') +
    (s.phase !== 'done' && s.phase !== 'cancelled' ? `<button data-act="cancel">取消会话</button>` : '') +
    `</div>` +
    `<table><tr><th>纸张</th><th>面</th><th>状态</th><th>尝试次数</th><th>裁定</th></tr>${rows}</table>` +
    `<div class="compare">对照 — 会话账本: 已发送 ${sent} / 已确认 ${acked} / 用户裁定已打印 ${resolved}；` +
    `打印机纸面计数: <b>${printer.printedCount}</b>（两边独立记账，差异即丢回执/重印）</div>` +
    `<h3>账本(发送与确认分开记账)</h3>` +
    `<div class="ledger"><table><tr><th>#</th><th>事件</th><th>时间</th></tr>${ledgerRows}</table></div>`;

  el.querySelectorAll('[data-act]').forEach((b) => {
    b.onclick = async () => {
      await post(`/api/sessions/${encodeURIComponent(s.id)}/action`, { action: b.dataset.act });
      refresh();
    };
  });
  el.querySelectorAll('[data-resolve]').forEach((b) => {
    b.onclick = async () => {
      await post(`/api/sessions/${encodeURIComponent(s.id)}/resolve`, {
        sheet: b.dataset.sheet,
        side: b.dataset.side,
        decision: b.dataset.resolve,
      });
      refresh();
    };
  });
}

document.getElementById('create-btn').onclick = async () => {
  const sheets = document
    .getElementById('sheets-input')
    .value.split(/[,，\s]+/)
    .map((x) => x.trim())
    .filter(Boolean);
  const r = await post('/api/sessions', { sheets });
  if (r.id) {
    selectedId = r.id;
    refresh();
  }
};

document.querySelectorAll('#printer-panel [data-p]').forEach((b) => {
  b.onclick = async () => {
    const a = b.dataset.p;
    if (a === 'lose-acks' || a === 'hold-acks') {
      await post('/api/printer', { action: a, value: !b.classList.contains('on') });
    } else {
      await post('/api/printer', { action: a });
    }
    refresh();
  };
});

document.getElementById('printer-jobs').addEventListener('click', async (e) => {
  const job = e.target.dataset && e.target.dataset.emit;
  if (job) {
    await post('/api/printer', { action: 'emit-ack', job: JSON.parse(job) });
    refresh();
  }
});

refresh();
setInterval(refresh, 1000);
