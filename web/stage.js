(() => {
  'use strict';

  const $ = (id) => document.getElementById(id);
  const kindLabel = {light: '灯光', curtain: '幕布'};
  const statusLabel = {confirmed: '已确认', unknown: '不确定'};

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

  function tickClock() {
    $('clock').textContent = new Date().toLocaleTimeString('zh-CN', {hour12: false});
  }

  function render(snapshot) {
    const pill = $('stageControl');
    if (snapshot.controller) {
      pill.textContent = `主控：${snapshot.controller}`;
      pill.className = 'pill pill-live';
    } else {
      pill.textContent = '无主控';
      pill.className = 'pill pill-idle';
    }

    const pos = snapshot.position;
    $('nowTitle').textContent = pos.title || '—';
    $('nowMeta').textContent = pos.cue_id ? `${pos.cue_id} · 第 ${pos.index + 1} / ${pos.total} 条` : '';

    const s = snapshot.standby;
    const standby = $('stageStandby');
    if (s) {
      standby.classList.add('standby-on');
      $('stageStandbyTitle').textContent = `${s.cue_id} · ${s.title}`;
      $('stageStandbyMeta').textContent = `rev ${s.revision} · ${s.operator}`;
    } else {
      standby.classList.remove('standby-on');
      $('stageStandbyTitle').textContent = '无待命';
      $('stageStandbyMeta').textContent = '等待主控置为待命';
    }

    const last = [...snapshot.receipts].reverse().find((r) => r.status === 'confirmed')
      || [...snapshot.receipts].reverse()[0];
    if (last) {
      $('lastEffect').textContent = `${last.cue_id} · ${last.cue_title}`;
      $('lastEffectMeta').textContent =
        `${statusLabel[last.status] || last.status} · ${last.request_id} · ${timeOf(last.at)}`;
      const card = $('lastEffect').closest('.last-effect');
      card.classList.toggle('effect-unknown', last.status === 'unknown');
    } else {
      $('lastEffect').textContent = '尚无执行记录';
      $('lastEffectMeta').textContent = '';
    }

    const rows = snapshot.cues.map((c) => {
      const badges = [];
      if (c.armed) badges.push('<span class="tag tag-armed">待命</span>');
      if (c.unknown) badges.push('<span class="tag tag-unknown">不确定</span>');
      if (c.last_receipt) badges.push(`<span class="tag tag-${c.last_receipt.status}">${escapeHTML(statusLabel[c.last_receipt.status] || c.last_receipt.status)}</span>`);
      const current = pos.cue_id === c.id ? ' row-current' : '';
      return `<tr class="stage-row${current}">
        <td class="seq">${String(c.seq).padStart(2, '0')}</td>
        <td><strong>${escapeHTML(c.title)}</strong><br><span class="detail">${escapeHTML(c.detail)}</span></td>
        <td><span class="kind kind-${escapeHTML(c.kind)}">${escapeHTML(kindLabel[c.kind] || c.kind)}</span></td>
        <td class="rev">rev ${c.revision}</td>
        <td class="badges">${badges.join(' ') || '<span class="muted">—</span>'}</td>
      </tr>`;
    }).join('');
    $('stageTable').innerHTML = rows;
    $('positionFoot').textContent = `展示位置 ${pos.index + 1} / ${pos.total} · 排练回退只移动此位置，不撤销已执行效果`;

    const receipts = [...snapshot.receipts].slice(-6).reverse();
    $('stageReceipts').innerHTML = receipts.length ? receipts.map((r) => `
      <article class="receipt receipt-${r.status}">
        <div class="receipt-top"><code>${escapeHTML(r.request_id)}</code><span class="status status-${r.status}">${escapeHTML(statusLabel[r.status] || r.status)}</span></div>
        <p class="receipt-title">${escapeHTML(r.cue_id)} · ${escapeHTML(r.cue_title)}</p>
        <p class="receipt-meta">${escapeHTML(timeOf(r.at))} · ${escapeHTML(r.operator)}${r.reason ? ` · 原因：${escapeHTML(r.reason)}` : ''}</p>
      </article>`).join('') : '<p class="empty">尚无执行收据</p>';
  }

  async function refresh() {
    try {
      const payload = await stageApi('/api/state', {});
      render(payload.snapshot);
    } catch (err) {
      $('stageControl').textContent = '同步失败';
    }
  }

  window.addEventListener('DOMContentLoaded', () => {
    tickClock();
    setInterval(tickClock, 1000);
    refresh();
    setInterval(() => { if (!document.hidden) refresh(); }, 2000);
    document.addEventListener('visibilitychange', () => { if (!document.hidden) refresh(); });
  });
})();
