/**
 * Pure view helpers shared by the browser UI and the tests. Everything here
 * returns plain data or HTML strings; nothing touches the DOM, so the same
 * code that the browser renders can be asserted directly under Node.
 */

export const TERMINAL_LABEL = {
  confirm: '已确认',
  cancel: '已取消',
  timeout: '超时',
  'window-closed': '窗口关闭',
  'parent-cancelled': '父请求取消',
};

export const RESOLUTION_LABEL = {
  confirmed: '确认',
  'cancelled-by-user': '用户取消',
  'cancelled-window-closed': '窗口关闭取消',
  'cancelled-timeout': '超时取消',
  'cancelled-parent': '父请求取消',
};

export const SCENARIO_META = {
  normal: ['嵌套正常返回', '父 p + 显式子框 c'],
  counterexample: ['子框取消交回父框', '取消 ≠ 确认'],
  recovery: ['迟到点击', '超时先按序号完成'],
  cycle: ['跨窗等待环', '拒绝新边，保留草稿'],
  'close-window': ['关闭窗口', '只取消拥有的请求'],
  fifo: ['同窗 FIFO', '无关请求串行'],
};

export function escapeHtml(value) {
  return String(value ?? '')
    .replaceAll('&', '&amp;')
    .replaceAll('<', '&lt;')
    .replaceAll('>', '&gt;')
    .replaceAll('"', '&quot;');
}

/** Status pill for a request row in the queue panel. */
export function requestStatus(req) {
  if (req.terminal) return {cls: 'status-queued', label: TERMINAL_LABEL[req.terminal.kind] ?? '完成'};
  if (req.waitOn) return {cls: 'status-waiting', label: '等待中'};
  if (req.status === 'open') return {cls: 'status-open', label: '可交互'};
  return {cls: 'status-queued', label: '排队'};
}

/** Flatten a request list into per-window queue groups for the queue panel. */
export function queueGroups(state) {
  return state.windows
    .map((win) => ({
      win,
      rows: state.requests
        .filter((r) => r.windowId === win.id)
        .map((r) => ({req: r, status: requestStatus(r)})),
    }))
    .filter((group) => group.rows.length);
}

/** Ordered wait edges, flagging cross-window edges and edges in the cycle. */
export function waitEdgeView(state) {
  const pairs = new Set();
  if (state.cycle?.path) {
    for (let i = 0; i < state.cycle.path.length - 1; i += 1) {
      pairs.add(`${state.cycle.path[i]}→${state.cycle.path[i + 1]}`);
    }
  }
  return state.waitEdges.map((e) => ({
    ...e,
    inCycle: pairs.has(`${e.from}→${e.to}`),
    crossWindow: e.fromWindowId !== e.toWindowId,
  }));
}

export function cycleBanner(cycle, requests = []) {
  if (!cycle) return null;
  const preserved = requests.find((r) => r.id === cycle.waiterId) ?? null;
  return {
    display: cycle.display,
    seq: cycle.seq,
    header: `拒绝新增等待，环路完整显示（seq ${cycle.seq}）`,
    footer: `只拒绝这一次等待；原请求保留${
      preserved ? `，${preserved.id} 的对话框与输入未被清空` : ''
    }。`,
    path: cycle.path,
  };
}

/** Terminal strip description for a settled dialog. */
export function terminalView(req) {
  if (!req.terminal) return null;
  return {
    kind: req.terminal.kind,
    label: TERMINAL_LABEL[req.terminal.kind] ?? req.terminal.kind,
    confirmed: req.terminal.confirmed,
    seq: req.terminal.seq,
    by: req.terminal.by,
    deliveredToParent: req.parentId ? req.parentId : null,
  };
}

/** Scenario result card markup. */
export function scenarioResultHtml(result) {
  const checks = result.assertions
    .map(
      (ok, index) =>
        `<div class="check-row"><span class="${ok ? 'ok' : 'bad'}">${ok ? '✓' : '✗'}</span>` +
        `<span>断言 ${index + 1} ${ok ? '通过' : '失败'}</span></div>`,
    )
    .join('');
  return (
    `<h3>${escapeHtml(result.title)} <span class="s-name">(${escapeHtml(result.scenario)})</span></h3>` +
    `<ol class="step-list">${result.steps
      .map((s) => `<li>seq ${s.seq} · ${escapeHtml(s.action)}</li>`)
      .join('')}</ol>` +
    checks +
    `<p class="scenario-detail">${escapeHtml(result.detail)}</p>`
  );
}

/** Format a wait resolution line for a waiter's dialog footer. */
export function resolutionLine(resolution) {
  return `${resolution.targetId} → ${
    resolution.confirmed ? '确认' : RESOLUTION_LABEL[resolution.outcome] ?? resolution.outcome
  }`;
}

/**
 * Simple invariant used by both UI and tests: a request may expose at most one
 * terminal result, and only a confirm may carry confirmed === true.
 */
export function terminalInvariants(state) {
  for (const req of state.requests) {
    if (req.terminal && req.terminal.seq > state.seq) return false;
    if (req.terminal && req.terminal.confirmed && req.terminal.kind !== 'confirm') return false;
  }
  return true;
}
