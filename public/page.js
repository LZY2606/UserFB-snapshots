// 页面侧：管理 SharedWorker 端口代次、租约心跳和界面。
// 代次判定与内容哈希复用 src/ 模块，与 Node 检查、SharedWorker 是同一份代码。
import { PageState } from '/src/page-controller.mjs';
import { contentHash } from '/src/lifecycle.mjs';

const $ = (sel) => document.querySelector(sel);
const logEl = $('#event-log');
const HEARTBEAT_MS = 2000;

// 每个页面上下文一个独立租约 id：不用 sessionStorage，避免“复制标签页”时
// 把租约 id 复制过去造成两个标签共享租约。页面存活期间该 id 保持不变；
// 重新加载页面视为新租约，旧租约由 Worker 心跳超时兜底回收。
const leaseId = 'lease-' + Math.random().toString(36).slice(2, 8) +
  '-' + Date.now().toString(36).slice(-4);
$('#lease-id').textContent = leaseId + (location.search || '');

const page = new PageState(leaseId);
let worker = null;
let port = null;
let oldPort = null; // 挂起前的旧端口，保留用于复现迟到消息
let heartbeat = null;
let chapters = [];
const subscribedContents = []; // 恢复时按原内容重新订阅（哈希由 Worker 计算）

function log(line, cls = '') {
  const div = document.createElement('div');
  div.className = 'log-line ' + cls;
  div.textContent = new Date().toLocaleTimeString() + '  ' + line;
  logEl.prepend(div);
}

function connect(generation) {
  // 每次 new SharedWorker 都会在同一个 Worker 上触发 onconnect，得到新端口代次
  worker = new SharedWorker('/shared-worker.js', 'chapter-index-worker');
  port = worker.port;
  port.onmessage = (ev) => onMessage(ev.data);
  port.start();
  port.postMessage({ type: 'hello', leaseId, generation });
  startHeartbeat();
}

function startHeartbeat() {
  stopHeartbeat();
  heartbeat = setInterval(() => {
    try {
      port.postMessage({ type: 'heartbeat', leaseId });
    } catch {
      stopHeartbeat();
    }
  }, HEARTBEAT_MS);
}
function stopHeartbeat() {
  if (heartbeat) clearInterval(heartbeat);
  heartbeat = null;
}

function send(msg) {
  // 冻结期间除“恢复”外不允许任何动作（恢复会先把 frozen 置回 false 再发消息）
  if (page.frozen) {
    log('页面已冻结，拒绝发送: ' + msg.type, 'bad');
    return;
  }
  try {
    port.postMessage(msg);
  } catch {
    log('端口已关闭，消息未送达: ' + msg.type, 'bad');
  }
}

// 所有定向回复先经过代次守卫，再决定是否更新页面
function onMessage(msg) {
  if (msg.type === 'hello-result') {
    log(`hello 代次${msg.generation || msg.current} ${msg.accepted ? '已接受' : '被拒绝(' + msg.reason + ')'}`,
      msg.accepted ? '' : 'bad');
    return;
  }
  if (msg.type === 'rpc-result' || msg.type === 'suspend-result' ||
      msg.type === 'resume-result' || msg.type === 'step-result' ||
      msg.type === 'late-run-rejected' || msg.type === 'replay-late-unavailable') {
    log('RPC: ' + JSON.stringify(msg), msg.accepted === false ? 'bad' : '');
    refreshSnapshot();
    return;
  }
  if (msg.type === 'worker-event') {
    log('Worker 事件: ' + JSON.stringify(msg.event), 'meta');
    refreshSnapshot();
    return;
  }
  if (msg.type === 'snapshot') {
    renderSnapshot(msg);
    return;
  }
  // directed: subscribed / progress / done
  const r = page.handle(msg);
  if (r.applied) {
    log(`应用消息 ${msg.type}（代次${msg.generation}，请求${msg.requestId}）`, 'ok');
    // 真实应用会在渲染确认后回 ack；冻结期间不确认，请求留痕在挂起快照里
    if (!page.frozen && msg.requestId) {
      send({ type: 'ack', leaseId, generation: page.generation, requestId: msg.requestId });
      page.ack(msg.requestId);
    }
  } else {
    log(`丢弃旧代次消息 ${msg.type}（消息代次${msg.generation} ≠ 当前${page.generation}）`, 'bad');
  }
  renderViews();
}

function renderViews() {
  const box = $('#views');
  box.innerHTML = '';
  for (const v of page.views.values()) {
    const div = document.createElement('div');
    div.className = 'view' + (v.done ? ' done' : '');
    div.innerHTML = `<code>${v.hash}</code> 进度 ${v.progress}/${v.total} ` +
      (v.done ? `✔ 完成${v.fromCache ? '（哈希缓存复用）' : '（本次计算）'}，词项 ${Object.keys(v.result.terms).length}` : '…运行中') +
      ` <small>runId=${v.lastRunId ?? '-'}</small>`;
    box.appendChild(div);
  }
}

function renderSnapshot(msg) {
  const el = $('#snapshot');
  el.innerHTML = '';
  for (const t of msg.snapshot.tasks) {
    const div = document.createElement('div');
    div.className = 'task state-' + t.state;
    div.textContent = `${t.hash}  ${t.state}  进度${t.progress}/${t.total}  ` +
      `租约[${t.leases.join(',') || '无'}]  runId=${t.runId}  ` +
      (t.restartable ? '可重启标记✓' : '') + (t.cached ? '已缓存✓' : '');
    el.appendChild(div);
  }
  $('#metrics').textContent = JSON.stringify(msg.metrics);
  renderViews();
}

function refreshSnapshot() {
  send({ type: 'snapshot' });
}

function selectedChapter() {
  const id = $('#chapter-select').value;
  return chapters.find((c) => c.id === id);
}

// ---- 按钮动作 ----

$('#btn-subscribe').onclick = () => {
  const ch = selectedChapter();
  if (!subscribedContents.includes(ch.content)) subscribedContents.push(ch.content);
  send({ type: 'subscribe', leaseId, generation: page.generation, content: ch.content });
  log(`订阅 ${ch.id}（代次${page.generation}）`);
};

// 逐步释放工作结果：每点一次只放出一个工作块
$('#btn-step').onclick = () => {
  const ch = selectedChapter();
  send({ type: 'step', hash: hashOf(ch.content) });
};

$('#btn-freeze').onclick = () => {
  // 先通知 Worker 挂起（其内部先快照未确认请求再释放租约），再冻结本页面；
  // 单线程内两步之间不会插入其他消息处理
  send({ type: 'suspend', leaseId });
  const snap = page.freeze();
  log(`模拟冻结：记录未确认请求 ${snap.pending.length} 条，租约已释放（不依赖 unload）`, 'warn');
  stopHeartbeat();
  oldPort = port; // 保留旧端口，便于复现迟到消息
  $('#state-pill').textContent = '已冻结';
  $('#state-pill').className = 'pill frozen';
};

$('#btn-resume').onclick = () => {
  const nextGen = page.generation + 1;
  const r = page.resume(nextGen);
  if (!r.accepted) {
    log('恢复被拒: ' + r.reason, 'bad');
    return;
  }
  connect(nextGen); // 新端口代次
  send({ type: 'resume', leaseId, generation: nextGen, contents: [...subscribedContents] });
  log(`恢复：新端口代次 ${nextGen}，旧端口仍保留但不再有权更新页面`, 'ok');
  $('#state-pill').textContent = '运行中';
  $('#state-pill').className = 'pill live';
};

// 直接关闭端口，不发任何 unload 通知；Worker 只能靠心跳超时兜底
$('#btn-close-port').onclick = () => {
  try {
    port.close();
  } catch {}
  stopHeartbeat();
  log('端口已关闭，且没有发送 unload 清理通知', 'warn');
  $('#state-pill').textContent = '端口已关闭';
  $('#state-pill').className = 'pill closed';
};

$('#btn-sweep').onclick = () => {
  // 用另一路连接触发 Worker 立即清扫，避免演示时等待自动周期
  const w = new SharedWorker('/shared-worker.js', 'chapter-index-worker');
  w.port.start();
  w.port.postMessage({ type: 'sweep-now' });
  log('请求 Worker 立即执行心跳清扫（仅清理超时租约）');
  setTimeout(() => w.port.close(), 1000);
  setTimeout(refreshSnapshot, 200);
};

// 旧端口上的迟到完成消息：页面代次守卫必须丢弃
$('#btn-late-on-old-port').onclick = () => {
  const ch = selectedChapter();
  const oldGen = page.generation - 1;
  if (!oldPort || oldGen < 1) {
    log('没有可用的旧端口/旧代次，请先执行一次冻结+恢复', 'bad');
    return;
  }
  oldPort.postMessage({
    type: 'replay-late',
    leaseId,
    generation: oldGen,
    hash: hashOf(ch.content),
    runId: 1,
  });
  log(`要求 Worker 在旧端口（代次${oldGen}）重放迟到完成消息`, 'warn');
};

// 底层计算的迟到完成消息：runId/取消状态守卫在 Worker 内拒绝
$('#btn-late-run').onclick = () => {
  const ch = selectedChapter();
  const v = [...page.views.values()].find((x) => x.hash === hashOf(ch.content));
  // 取一个必然过期的 runId：优先用上一代 runId，否则用一个不可能的大值
  const staleRun = v?.lastRunId && v.lastRunId > 1 ? v.lastRunId - 1 : 9999;
  send({ type: 'late-completion', hash: hashOf(ch.content), runId: staleRun });
  log('发送底层迟到完成消息 runId=' + staleRun, 'warn');
};

$('#btn-refresh').onclick = refreshSnapshot;

// 与 Worker 相同的内容哈希，仅用于 UI 寻址
function hashOf(text) {
  return contentHash(text);
}

fetch('/data/chapters.json')
  .then((r) => r.json())
  .then((data) => {
    chapters = data.chapters;
    const sel = $('#chapter-select');
    for (const c of chapters) {
      const opt = document.createElement('option');
      opt.value = c.id;
      opt.textContent = c.title;
      sel.appendChild(opt);
    }
    connect(1);
    refreshSnapshot();
    log('页面已加载，租约 ' + leaseId + '，端口代次 1');
  });
