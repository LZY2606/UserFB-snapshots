// Browser console controller.  No frameworks, no external assets.

(() => {
  const PHASE_LABELS = {
    'printing-fronts': '正在送正面',
    'await-flip': '等待人工翻纸',
    'printing-backs': '正在送背面（反序）',
    completed: '已完成',
    cancelled: '已取消',
  };
  const SIDE_STATE_LABELS = {
    pending: '未发送',
    sent: '已发送待回执',
    confirmed: '已确认',
    uncertain: '不确定',
    dropped: '已丢弃',
  };
  const ATTEMPT_STATE_LABELS = {
    sent: '已发送',
    acked: '回执已确认',
    uncertain: '不确定',
    'confirmed-manual': '人工确认已打印',
  };
  const EVENT_LABELS = {
    'session-created': '会话创建',
    sent: '发送纸面',
    ack: '收到回执并确认',
    'receipt-rejected': '回执被拒绝',
    'side-uncertain': '纸面转为不确定',
    disconnect: '断连',
    reconnect: '重新连接',
    'flip-confirmed': '人工翻纸确认',
    'reprint-requested': '选择重印',
    'uncertain-resolved': '人工判定已打印',
    'side-dropped': '取消丢弃未发送面',
    'phase-changed': '阶段变化',
    'dispatch-error': '发送到打印机失败',
  };

  const $ = (id) => document.getElementById(id);
  const state = {
    server: null,
    sessionId: null,
    es: null,
    noticeTimer: null,
  };

  function escapeHtml(value) {
    return String(value).replace(/[&<>"']/g, (ch) => ({
      '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;',
    })[ch]);
  }

  function notice(message, kind = 'ok') {
    const el = $('notice');
    el.textContent = message;
    el.hidden = false;
    el.className = kind === 'bad' ? 'notice bad' : 'notice';
    clearTimeout(state.noticeTimer);
    state.noticeTimer = setTimeout(() => { el.hidden = true; }, 6000);
  }

  function formatTime(iso) {
    if (!iso) return '';
    const date = new Date(iso);
    if (Number.isNaN(date.getTime())) return iso;
    return date.toLocaleTimeString('zh-CN', {hour12: false});
  }

  function shortId(id) {
    return id ? id.slice(0, 8) : '';
  }

  async function api(method, path, body) {
    const response = await fetch(path, {
      method,
      headers: body ? {'content-type': 'application/json'} : undefined,
      body: body ? JSON.stringify(body) : undefined,
    });
    const data = await response.json().catch(() => ({}));
    if (!response.ok) {
      throw new Error(data.error || `HTTP ${response.status}`);
    }
    return data;
  }

  function sessionAction(action, body = {}) {
    if (!state.sessionId) return;
    execute(() => api('POST', `/api/sessions/${encodeURIComponent(state.sessionId)}/${action}`, body));
  }

  function printerAction(action, body = {}) {
    if (!state.sessionId) return;
    execute(() => api('POST', `/api/sessions/${encodeURIComponent(state.sessionId)}/printer/${action}`, body));
  }

  async function execute(fn) {
    try {
      const data = await fn();
      const result = data && data.result;
      const failed = result && result.reason
        && (result.sent === false || result.flipped === false
          || result.resolved === false || result.cancelled === false);
      if (failed) notice(`未执行：${reasonText(result.reason)}`, 'bad');
      else if (result && result.accepted === false && result.reason) {
        notice(`回执被拒绝：${reasonText(result.reason)}`, 'bad');
      }
      await refresh();
    } catch (error) {
      notice(`操作失败：${error.message}`, 'bad');
    }
  }

  const reasonText = (reason) => ({
    disconnected: '会话处于断连状态',
    'printer-paused': '打印机已暂停',
    'printer-link-down': '打印机连接已断开',
    'uncertain-pending': '仍有不确定纸面需要人工判断',
    outstanding: '上一面尚未收到回执',
    'already-started': '会话已经开始',
    'wrong-phase': '当前阶段不允许该操作',
    'no-printer': '打印机模拟器不可用',
    'session-cancelled': '会话已取消',
    duplicate: '重复回执',
    'stale-attempt': '旧尝试的迟到回执',
    'unknown-attempt': '未知尝试',
    'session-mismatch': '回执属于其他会话',
    'side-mismatch': '回执纸面与尝试绑定不符',
    'not-outstanding': '该尝试不处于待回执状态',
    completed: '已完成',
    cancelled: '已取消',
    'no-pending-side': '没有待发送纸面',
  }[reason] || reason);

  // ---------- rendering ----------

  function currentBundle(serverState) {
    if (!serverState || !state.sessionId) return null;
    const session = serverState.sessions.find((item) => item.id === state.sessionId);
    if (!session) return null;
    const printer = serverState.printers.find((item) => item.sessionId === state.sessionId);
    return {session, printer};
  }

  function render(serverState) {
    state.server = serverState;
    if (serverState && serverState.serverTime) {
      $('serverclock').textContent = `服务器时间 ${formatTime(serverState.serverTime)}`;
    }
    renderSessionList(serverState);
    const bundle = currentBundle(serverState);
    if (!bundle) {
      $('emptyState').hidden = false;
      $('sessionView').hidden = true;
      return;
    }
    $('emptyState').hidden = true;
    $('sessionView').hidden = false;
    renderSession(bundle.session, bundle.printer);
  }

  function renderSessionList(serverState) {
    const list = $('sessionList');
    if (!serverState || serverState.sessions.length === 0) {
      list.innerHTML = '<p class="hint">暂无会话。</p>';
      return;
    }
    list.innerHTML = serverState.sessions.map((session) => `
      <button class="session-item ${session.id === state.sessionId ? 'active' : ''}" data-session="${escapeHtml(session.id)}">
        <span class="sid">${escapeHtml(shortId(session.id))} · ${escapeHtml(PHASE_LABELS[session.phase] || session.phase)}</span>
        <span class="meta">${session.summary.confirmedSides}/${session.summary.totalSides} 面已确认 · 不确定 ${session.summary.uncertainSides}</span>
      </button>`).join('');
    for (const button of list.querySelectorAll('[data-session]')) {
      button.addEventListener('click', () => selectSession(button.dataset.session));
    }
  }

  function renderSession(session, printer) {
    const summary = session.summary;
    $('sessionTitle').textContent = `会话 ${session.id}`;
    $('sessionMeta').textContent =
      `创建于 ${formatTime(session.createdAt)} · ${session.sheets.length} 张纸 · 共 ${summary.totalSides} 面 · 链接：` +
      (session.transport === 'connected' ? '已连接' : '已断开');
    $('sessionMeta').className = 'sub' + (session.transport === 'disconnected' ? ' muted' : '');

    // Action availability
    const canStart = session.phase === 'printing-fronts' && session.attempts.length === 0
      && session.transport === 'connected';
    $('startBtn').disabled = !canStart;
    const blocked = session.transport !== 'connected' || summary.uncertainSides > 0
      || session.currentSend !== null;
    $('sendNextBtn').disabled = !['printing-fronts', 'printing-backs'].includes(session.phase) || blocked;
    $('flipBtn').disabled = session.phase !== 'await-flip' || summary.uncertainSides > 0;
    $('cancelBtn').disabled = ['completed', 'cancelled'].includes(session.phase);

    renderPhase(session);
    renderPhaseBanner(session, printer);
    renderCounters(session);
    renderSheets(session);
    renderUncertain(session);
    renderPrinterCounts(printer, session);
    renderAppCounts(session);
    renderComparison(session, printer);
    renderPrinterStatus(printer);
    renderAttempts(session);
    renderEvents(session);
  }

  function renderPhase(session) {
    const current = session.phase;
    const done = session.phase === 'completed';
    const cancelled = session.phase === 'cancelled';
    const order = {completed: 4, cancelled: 4};
    const position = order[current] ?? ['printing-fronts', 'await-flip', 'printing-backs', 'completed'].indexOf(current);
    const items = ['printing-fronts', 'await-flip', 'printing-backs', 'completed'];
    const labels = ['1 送正面', '2 等待人工翻纸', '3 送背面（反序）', '4 完成'];
    $('phaseStrip').innerHTML = labels.map((label, index) => {
      let cls = '';
      if (!cancelled && index < position) cls = 'done';
      if (!cancelled && index === position) cls = 'current';
      if (cancelled) cls = index <= position ? 'done' : '';
      return `<li class="${cls}" data-phase="${items[index]}">${label}</li>`;
    }).join('');
  }

  function renderPhaseBanner(session, printer) {
    const banner = $('phaseBanner');
    let text = '';
    let kind = '';
    switch (session.phase) {
      case 'printing-fronts':
        text = `按纸张顺序逐面送正面。当前已确认 ${session.summary.frontsConfirmed}/${session.fronts.length} 面。`;
        break;
      case 'await-flip':
        text = `所有正面已确认，打印机已停。请把整叠纸翻面并按提示放回，确认后才会开始送背面。`
          + ` 背面将按反序送出：${session.backs.map((side) => side.sheetId).join(' → ')}。`;
        kind = 'warn';
        break;
      case 'printing-backs':
        text = `背面按纸张反序送出（第一张纸的背面最后）：${session.backs.map((side) => side.sheetId).join(' → ')}。`
          + ` 当前已确认 ${session.summary.backsConfirmed}/${session.backs.length} 面。`;
        break;
      case 'completed':
        text = '全部纸面都已收到确认，会话完成。';
        kind = 'ok';
        break;
      case 'cancelled':
        text = '会话已取消。只有未发送的纸面被丢弃；已确认和不确定记录仍然保留。';
        kind = 'bad';
        break;
      default:
        text = session.phase;
    }
    if (session.summary.uncertainSides > 0) {
      text += ` 有 ${session.summary.uncertainSides} 面处于不确定状态，需人工判断。`;
      kind = 'bad';
    } else if (session.transport === 'disconnected') {
      text += ' 与打印机的连接已断开，不会自动重发。';
      kind = 'bad';
    } else if (printer && printer.paused && session.phase !== 'cancelled') {
      text += ' 打印机已暂停，纸面命令排队中。';
      kind = 'warn';
    }
    banner.textContent = text;
    banner.className = 'phase-banner' + (kind ? ' ' + kind : '');
  }

  function counterHtml(value, label) {
    return `<div class="counter"><div class="num">${escapeHtml(value)}</div><div class="lbl">${escapeHtml(label)}</div></div>`;
  }

  function renderCounters(session) {
    const s = session.summary;
    $('counters').innerHTML = [
      counterHtml(`${s.confirmedSides}/${s.totalSides}`, '已确认纸面'),
      counterHtml(s.uncertainSides, '不确定纸面'),
      counterHtml(s.sentAttempts, '发送尝试'),
      counterHtml(s.acknowledgedAttempts, '收到回执'),
      counterHtml(s.reprints, '重印选择'),
      counterHtml(s.manualFlips, '人工翻纸确认'),
    ].join('');
  }

  function sideRow(side) {
    const stateLabel = side.state === 'confirmed' && side.resolution === 'printed'
      ? '人工判定已打印'
      : (SIDE_STATE_LABELS[side.state] || side.state);
    return `<div class="side-row">
      <span class="side-name">${side.side === 'front' ? '正面' : '背面'}</span>
      <span class="muted">${escapeHtml(side.pageId)}</span>
      <span class="state state-${escapeHtml(side.state)}">${escapeHtml(stateLabel)}</span>
    </div>`;
  }

  function renderSheets(session) {
    $('sheets').innerHTML = session.sheets.map((sheet) => `
      <div class="sheet">
        <div class="sheet-id">纸张 ${escapeHtml(sheet.id)} · 第 ${sheet.index + 1} 张</div>
        ${sideRow(sheet.front)}
        ${sideRow(sheet.back)}
      </div>`).join('');
  }

  function renderUncertain(session) {
    const box = $('uncertainBox');
    if (session.uncertain.length === 0) {
      box.hidden = true;
      return;
    }
    box.hidden = false;
    $('uncertainList').innerHTML = session.uncertain.map((side) => `
      <div class="uncertain-item">
        <div class="who">
          <div>${side.side === 'front' ? '正面' : '背面'} ${escapeHtml(side.pageId)}（纸张 ${escapeHtml(side.sheetId)}）</div>
          <div class="muted">尝试 #${escapeHtml(side.attemptSeq)} 已发出，未收到回执</div>
        </div>
        <div class="acts">
          <button class="primary" data-resolve-printed="${escapeHtml(side.key)}">打印机已出纸</button>
          <button class="accent" data-resolve-reprint="${escapeHtml(side.key)}">需要重印</button>
        </div>
      </div>`).join('');
    for (const button of box.querySelectorAll('[data-resolve-printed]')) {
      button.addEventListener('click', () => sessionAction('resolve', {sideKey: button.dataset.resolvePrinted, choice: 'printed'}));
    }
    for (const button of box.querySelectorAll('[data-resolve-reprint]')) {
      button.addEventListener('click', () => sessionAction('resolve', {sideKey: button.dataset.resolveReprint, choice: 'reprint'}));
    }
  }

  function countList(rows) {
    return rows.map(([label, value]) => `<dt>${escapeHtml(label)}</dt><dd>${escapeHtml(value)}</dd>`).join('');
  }

  function renderPrinterCounts(printer, session) {
    if (!printer) {
      $('printerCounts').innerHTML = '<dt>打印机</dt><dd>不可用</dd>';
      return;
    }
    $('printerCounts').innerHTML = countList([
      ['物理出纸总数', printer.paper.total],
      ['正面纸面', printer.paper.fronts],
      ['背面纸面', printer.paper.backs],
      ['重复打印纸面', printer.paper.duplicates],
      ['排队中的纸面命令', printer.paper.queuedCommands],
      ['已投递回执', printer.paper.deliveredReceipts],
      ['丢失回执', printer.paper.lostReceipts],
      ['待投递回执', printer.paper.pendingReceipts],
    ]);
  }

  function renderAppCounts(session) {
    const s = session.summary;
    $('appCounts').innerHTML = countList([
      ['纸面总数', s.totalSides],
      ['已确认（正面/背面）', `${s.frontsConfirmed} / ${s.backsConfirmed}`],
      ['不确定', s.uncertainSides],
      ['未发送', s.pendingSides],
      ['取消丢弃', s.droppedSides],
      ['发送尝试总数', s.sentAttempts],
      ['回执确认尝试', s.acknowledgedAttempts],
      ['人工判定已打印', s.operatorConfirmedAttempts],
      ['不确定尝试', s.uncertainAttempts],
    ]);
  }

  function renderComparison(session, printer) {
    const s = session.summary;
    const paper = printer ? printer.paper : {total: 0, fronts: 0, backs: 0, duplicates: 0};
    $('comparison').innerHTML = countList([
      ['物理纸面 vs 已确认', `${paper.total} : ${s.confirmedSides}`],
      ['正面 物理/确认', `${paper.fronts} / ${s.frontsConfirmed}`],
      ['背面 物理/确认', `${paper.backs} / ${s.backsConfirmed}`],
      ['重印选择次数', s.reprints],
      ['人工翻纸确认次数', s.manualFlips],
      ['断连次数', s.disconnects],
      ['重复回执', s.duplicateReceipts],
      ['被拒回执（含旧尝试迟到）', `${s.rejectedReceipts}（迟到 ${s.staleReceipts}）`],
    ]);
  }

  function renderPrinterStatus(printer) {
    const el = $('printerStatus');
    if (!printer) {
      el.textContent = '不可用';
      el.className = 'pill pill-bad';
      return;
    }
    const parts = [];
    if (!printer.linked) parts.push('连接断开');
    if (printer.paused) parts.push('已暂停');
    if (printer.autoAck) parts.push('自动回执');
    if (printer.paper.queuedCommands > 0) parts.push(`排队 ${printer.paper.queuedCommands}`);
    el.textContent = parts.join(' · ') || '正常';
    el.className = 'pill ' + (!printer.linked ? 'pill-bad' : (printer.paused ? 'pill-warn' : 'pill-ok'));
  }

  function renderAttempts(session) {
    if (session.attempts.length === 0) {
      $('attemptRows').innerHTML = '<tr><td colspan="6" class="muted">尚未发送任何纸面。</td></tr>';
      return;
    }
    $('attemptRows').innerHTML = session.attempts.slice().reverse().map((attempt) => {
      const stateText = ATTEMPT_STATE_LABELS[attempt.state] || attempt.state;
      const cls = attempt.state === 'uncertain' ? 'warn' : (attempt.state === 'acked' || attempt.state === 'confirmed-manual' ? '' : '');
      const ack = attempt.ackedAt ? formatTime(attempt.ackedAt) : (attempt.resolution === 'reprint' ? '选择重印' : '—');
      return `<tr>
        <td>#${escapeHtml(attempt.seq)}</td>
        <td>${escapeHtml(attempt.sideKey)}</td>
        <td>${escapeHtml(attempt.pageId)}</td>
        <td>${formatTime(attempt.sentAt)} <span class="muted">${attempt.via === 'reprint' ? '(重印)' : ''}</span></td>
        <td class="${cls}">${escapeHtml(stateText)}</td>
        <td>${escapeHtml(ack)}</td>
      </tr>`;
    }).join('');
  }

  function eventDetail(event) {
    const parts = [];
    if (event.from && event.to) parts.push(`${event.from} → ${event.to}`);
    if (event.attemptSeq !== undefined && event.attemptSeq !== null) parts.push(`尝试 #${event.attemptSeq}`);
    if (event.sideKey) parts.push(event.sideKey);
    if (event.pageId) parts.push(event.pageId);
    if (event.reason) parts.push(event.reason);
    if (event.resolution) parts.push(event.resolution);
    if (event.choice) parts.push(event.choice);
    if (event.confirmedFronts) parts.push(`正面确认 ${event.confirmedFronts}`);
    if (event.dropped !== undefined) parts.push(`丢弃 ${event.dropped}`);
    if (event.uncertain !== undefined && typeof event.uncertain === 'number') parts.push(`不确定 ${event.uncertain}`);
    return parts.join(' · ');
  }

  function renderEvents(session) {
    if (session.events.length === 0) {
      $('eventRows').innerHTML = '<tr><td colspan="4" class="muted">暂无事件。</td></tr>';
      return;
    }
    $('eventRows').innerHTML = session.events.slice().reverse().map((event) => {
      const kind = event.type === 'receipt-rejected'
        ? (event.reason === 'duplicate' ? 'warn' : 'bad')
        : (event.type === 'side-uncertain' || event.type === 'disconnect' ? 'warn' : '');
      return `<tr>
        <td>${event.seq}</td>
        <td>${formatTime(event.at)}</td>
        <td class="${kind}"><span class="ev-type">${escapeHtml(EVENT_LABELS[event.type] || event.type)}</span></td>
        <td class="muted">${escapeHtml(eventDetail(event))}</td>
      </tr>`;
    }).join('');
  }

  // ---------- session selection / creation ----------

  function selectSession(sessionId) {
    state.sessionId = sessionId;
    try { localStorage.setItem('printSessionId', sessionId); } catch { /* private mode */ }
    const url = new URL(window.location.href);
    url.hash = `session=${encodeURIComponent(sessionId)}`;
    window.history.replaceState(null, '', url);
    if (state.server) render(state.server);
  }

  function parseSheets(text) {
    const lines = text.split(/\r?\n/).map((line) => line.trim()).filter(Boolean);
    if (lines.length === 0) throw new Error('请至少输入一张纸');
    return lines.map((line, index) => {
      if (line.includes(':')) {
        const [id, frontPageId, backPageId] = line.split(':').map((part) => part.trim());
        if (!id || !frontPageId || !backPageId) throw new Error(`第 ${index + 1} 行格式应为 s1:正面ID:背面ID`);
        return {id, frontPageId, backPageId};
      }
      return line;
    });
  }

  async function createSession(event) {
    event.preventDefault();
    let sheets;
    try {
      sheets = parseSheets($('sheetInput').value);
    } catch (error) {
      notice(error.message, 'bad');
      return;
    }
    try {
      const created = await api('POST', '/api/sessions', {
        sheets,
        autoAck: $('autoAck').checked,
        latencyMs: Number($('latency').value) || 0,
      });
      notice(`会话 ${shortId(created.session.id)} 已创建。点“开始送正面”开始。`);
      selectSession(created.session.id);
      await refresh();
    } catch (error) {
      notice(`创建失败：${error.message}`, 'bad');
    }
  }

  // ---------- server sync ----------

  async function refresh() {
    try {
      const data = await api('GET', '/api/state');
      render(data);
      setConnection('ok', '已连接');
    } catch (error) {
      setConnection('bad', '服务不可用');
    }
  }

  function setConnection(kind, text) {
    const el = $('connection');
    el.textContent = text;
    el.className = 'pill ' + (kind === 'ok' ? 'pill-ok' : kind === 'bad' ? 'pill-bad' : 'pill-warn');
  }

  function connectEvents() {
    if (state.es) state.es.close();
    const es = new EventSource('/api/events');
    state.es = es;
    setConnection('warn', '同步中…');
    es.addEventListener('state', (event) => {
      try {
        const data = JSON.parse(event.data);
        setConnection('ok', '已连接');
        render(data);
      } catch {
        // ignore malformed frame
      }
    });
    es.onopen = () => setConnection('ok', '已连接');
    es.onerror = () => setConnection('bad', '连接中断，浏览器将自动重连');
  }

  function restoreSelection() {
    const fromHash = new URLSearchParams(window.location.hash.replace(/^#/, '')).get('session');
    let stored = null;
    try { stored = localStorage.getItem('printSessionId'); } catch { /* private mode */ }
    return fromHash || stored;
  }

  // ---------- boot ----------

  function bind() {
    $('createForm').addEventListener('submit', createSession);
    $('startBtn').addEventListener('click', () => sessionAction('start'));
    $('sendNextBtn').addEventListener('click', () => sessionAction('send-next'));
    $('flipBtn').addEventListener('click', () => sessionAction('flip'));
    $('disconnectBtn').addEventListener('click', () => {
      if (window.confirm('断连会让已发出但未回执的纸面变为不确定；不会自动重发。继续？')) {
        sessionAction('disconnect');
      }
    });
    $('reconnectBtn').addEventListener('click', () => sessionAction('reconnect'));
    $('cancelBtn').addEventListener('click', () => {
      if (window.confirm('取消只会丢弃尚未发送的纸面，已确认和不确定记录会保留。继续？')) {
        sessionAction('cancel');
      }
    });
    for (const button of document.querySelectorAll('[data-printer]')) {
      button.addEventListener('click', () => {
        const action = button.dataset.printer;
        if (action === 'replay-page' && !window.confirm('会让打印机多吐出一张纸，应用应拒绝重复回执。继续？')) return;
        if (action === 'link-down' && !window.confirm('断开后未送达的回执会丢失，相关纸面会变为不确定且不会自动重发。继续？')) return;
        const body = {};
        if (action === 'late-receipt') {
          body.attemptSeq = staleAttemptSeq();
        }
        printerAction(action, body);
      });
    }
    window.addEventListener('hashchange', () => {
      const id = new URLSearchParams(window.location.hash.replace(/^#/, '')).get('session');
      if (id && id !== state.sessionId) selectSession(id);
    });
  }

  function staleAttemptSeq() {
    // Prefer an attempt that has been superseded for the same side: that makes
    // the "old attempt must not confirm the new attempt" rule visible.
    const bundle = currentBundle(state.server);
    if (!bundle) return 1;
    const attempts = bundle.session.attempts;
    const latestBySide = new Map();
    for (const attempt of attempts) latestBySide.set(attempt.sideKey, attempt.seq);
    const stale = attempts.find((attempt) => attempt.seq < latestBySide.get(attempt.sideKey));
    if (stale) return stale.seq;
    return attempts.length ? attempts[0].seq : 1;
  }
  async function boot() {
    bind();
    const preferred = restoreSelection();
    if (preferred) state.sessionId = preferred;
    await refresh();
    // If the remembered session no longer exists, fall back to the first one.
    if (state.sessionId && (!state.server || !state.server.sessions.some((item) => item.id === state.sessionId))) {
      const first = state.server && state.server.sessions[0];
      state.sessionId = first ? first.id : null;
      render(state.server);
    }
    connectEvents();
  }

  boot();
})();
