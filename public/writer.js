/**
 * writer.js —— 第二个写入标签：播种、制造变化、持有连接阻塞、发起升级/删库。
 * 同样只使用浏览器原生 IndexedDB，不请求后端修改数据。
 */

import { DEMO_DB_NAME } from './core.js';
import { createPeerRegistry, findBlockerPeers, blockerSourceRows, escapeHtml, shortId } from './peer.js';
import { seedDemoDatabase, openPlainDb, applyUpgrade, demoCounts } from './demo.js';
import { $, createLogger, createToast, withBusy } from './ui.js';

const log = createLogger($('#w-log-list'));
const toast = createToast($('#w-toast-host'));

const registry = createPeerRegistry({ role: 'writer', label: '写入标签' });
registry.setLabel(`写入标签 #${shortId(registry.tabId)}`);
$('#tab-id-text').textContent = '#' + shortId(registry.tabId);
registry.subscribe((msg) => {
  if (msg.type === 'peers') renderPeers(msg.peers || []);
  else if (msg.type === 'data-changed') {
    log(`检查器标签报告数据变化：${msg.change || '已写入'}`, 'event');
    refreshStoreOptions().catch(() => {});
    refreshCounts().catch(() => {});
  } else if (msg.type === 'blocked') {
    log(`检查器标签 #${shortId(msg.from)} 发起${msg.operation === 'delete' ? '删除数据库' : '升级'}并被阻塞（本标签若持有连接即是来源之一）`, 'warn');
    if (heldDb && msg.db === DEMO_DB_NAME && $('#hold-policy').value === 'hold') showRemoteBanner(msg);
  } else if (msg.type === 'released' || msg.type === 'connection-released') {
    log(`对端 #${shortId(msg.from)} 已放行`, 'event');
  }
});
renderPeers(registry.snapshot());

let heldDb = null;
let activeWait = null;
let blockerTimer = null;

init();

async function init() {
  bind();
  await refreshStoreOptions();
  await refreshCounts();
  log('写入标签已加载：可制造新增/改值/删除/升级/持连接阻塞等变化', 'ok');
}

function bind() {
  $('#btn-w-seed').addEventListener('click', onSeed);
  $('#btn-w-refresh-counts').addEventListener('click', refreshCounts);
  $('#btn-w-add-late').addEventListener('click', () => scenarioAddLate());
  $('#btn-w-modify-a').addEventListener('click', () => scenarioModifyA());
  $('#btn-w-delete-a').addEventListener('click', () => scenarioDeleteA());
  $('#btn-w-add-s2').addEventListener('click', () => scenarioAddS2());
  $('#btn-w-put').addEventListener('click', customPut);
  $('#btn-w-delete-key').addEventListener('click', customDelete);
  $('#hold-toggle').addEventListener('change', onHoldToggle);
  $('#btn-w-upgrade').addEventListener('click', () => startDbOperation('upgrade'));
  $('#btn-w-delete-db').addEventListener('click', () => startDbOperation('delete'));
  $('#btn-w-cancel-wait').addEventListener('click', cancelWait);
  $('#btn-w-refresh-blockers').addEventListener('click', renderBlockerSources);
}

/* ---------------- peer 列表 ---------------- */

function renderPeers(peers) {
  const list = $('#w-peer-list');
  if (!peers.length) {
    list.innerHTML = '<li class="peer-empty">暂无其它标签登记。</li>';
    return;
  }
  list.innerHTML = peers
    .map((p) => {
      const conns = (p.connections || []).map((c) => `v${c.version} ${escapeHtml(c.db)}（${escapeHtml(c.purpose)}）`).join('；');
      const isSelf = p.tabId === registry.tabId;
      return `<li class="peer-item" data-testid="w-peer-item">
        <div class="peer-head">
          <span class="role-badge role-${p.role}">${p.role === 'writer' ? '写入标签' : '检查器'}</span>
          <strong>${escapeHtml(p.label)}</strong><code>#${escapeHtml(shortId(p.tabId))}</code>
          ${isSelf ? '<span class="badge badge-warn" style="padding:1px 8px">本标签</span>' : ''}
        </div>
        <div class="peer-conn">${conns ? '连接：' + conns : '未持有 IDB 连接'}</div>
      </li>`;
    })
    .join('');
}

/* ---------------- 播种 / 计数 / 仓下拉 ---------------- */

async function onSeed() {
  await withBusy($('#btn-w-seed'), async () => {
    try {
      await seedDemoDatabase({ onLog: (m) => log(m, 'ok') });
      toast('演示数据已重置', 'ok');
      await refreshStoreOptions();
      await refreshCounts();
      registry.post({ type: 'data-changed', db: DEMO_DB_NAME, change: 'writer 重置了演示数据' });
    } catch (err) {
      log('播种失败：' + err.message, 'error');
      toast('播种失败：' + err.message, 'error');
    }
  });
}

async function refreshStoreOptions() {
  const select = $('#w-store');
  let names = [];
  try {
    const db = await openPlainDb(DEMO_DB_NAME);
    names = [...db.objectStoreNames];
    db.close();
  } catch {
    names = ['events', 'sessions', 'kv'];
  }
  const current = select.value;
  select.innerHTML = names.map((n) => `<option value="${escapeHtml(n)}">${escapeHtml(n)}</option>`).join('');
  if (names.includes(current)) select.value = current;
}

async function refreshCounts() {
  try {
    const db = await openPlainDb(DEMO_DB_NAME);
    const counts = await demoCounts(db);
    db.close();
    $('#w-counts').textContent = Object.entries(counts).map(([k, v]) => `${k}=${v}`).join('  ·  ');
    return counts;
  } catch (err) {
    $('#w-counts').textContent = '演示库不存在，请先播种';
    log('读取计数失败：' + err.message, 'warn');
    return null;
  }
}

/* ---------------- 写操作原语 ---------------- */

async function mutate(storeName, key, value, { deleteKey = false, changeLabel = '' } = {}) {
  const db = await openPlainDb(DEMO_DB_NAME);
  try {
    await new Promise((resolve, reject) => {
      const tx = db.transaction(storeName, 'readwrite');
      const store = tx.objectStore(storeName);
      if (deleteKey) store.delete(key);
      else store.put(value, key);
      tx.oncomplete = () => resolve();
      tx.onabort = () => reject(tx.error || new Error('写入事务被中止'));
      tx.onerror = () => reject(tx.error || new Error('写入事务失败'));
    });
  } finally {
    db.close();
  }
  log(`${deleteKey ? '删除' : '写入'} ${storeName} / ${display(key)} ${deleteKey ? '' : '= ' + previewValue(value)}`, 'ok');
  registry.post({ type: 'data-changed', db: DEMO_DB_NAME, change: changeLabel || `${deleteKey ? '删除' : '写入'} ${storeName}:${display(key)}` });
  await refreshCounts();
}

function display(key) {
  return typeof key === 'string' ? key : JSON.stringify(key);
}
function previewValue(v) {
  const s = typeof v === 'string' ? v : JSON.stringify(v);
  return s.length > 70 ? s.slice(0, 67) + '…' : s;
}

async function scenarioAddLate() {
  try {
    await mutate('events', 'session:s1:late', {
      key: 'session:s1:late', sessionId: 's1', seq: 99, type: 'late-add',
      payload: 'preview 之后由写入标签新增，同样匹配 session:s1: 前缀',
      createdAt: new Date().toISOString(),
    }, { changeLabel: '新增计划外键 session:s1:late（匹配 S1 前缀）' });
    toast('已新增 session:s1:late —— 回检查器确认，它不应被删', 'ok', 4600);
  } catch (err) { log(err.message, 'error'); toast(err.message, 'error'); }
}

async function scenarioModifyA() {
  try {
    await mutate('kv', 'a', 'a:v2', { changeLabel: '把 kv.a 的值从 a:v1 改为 a:v2' });
    toast('kv.a 已改为 a:v2 —— 检查器重验摘要应拦截', 'warn', 4600);
  } catch (err) { log(err.message, 'error'); toast(err.message, 'error'); }
}

async function scenarioDeleteA() {
  try {
    await mutate('kv', 'a', undefined, { deleteKey: true, changeLabel: '删除了 kv.a（计划键消失）' });
    toast('kv.a 已删除 —— 检查器重验应报告键缺失', 'warn', 4600);
  } catch (err) { log(err.message, 'error'); toast(err.message, 'error'); }
}

async function scenarioAddS2() {
  try {
    await mutate('events', 'session:s2:late', {
      key: 'session:s2:late', sessionId: 's2', seq: 99, type: 'late-add',
      payload: 'another session late record', createdAt: new Date().toISOString(),
    }, { changeLabel: '追加 S2 记录 session:s2:late' });
    toast('已追加 S2 记录', 'ok');
  } catch (err) { log(err.message, 'error'); toast(err.message, 'error'); }
}

async function customPut() {
  const store = $('#w-store').value;
  const key = $('#w-key').value.trim();
  const raw = $('#w-value').value;
  if (!key) { toast('请输入键', 'warn'); return; }
  let value;
  try {
    value = JSON.parse(raw);
  } catch {
    value = raw; // 非 JSON 时按字符串存储
  }
  try {
    await mutate(store, key, value, { changeLabel: `自定义写入 ${store}:${key}` });
    toast(`已写入 ${store} / ${key}`, 'ok');
  } catch (err) { log(err.message, 'error'); toast(err.message, 'error'); }
}

async function customDelete() {
  const store = $('#w-store').value;
  const key = $('#w-key').value.trim();
  if (!key) { toast('请输入键', 'warn'); return; }
  try {
    await mutate(store, key, undefined, { deleteKey: true, changeLabel: `自定义删除 ${store}:${key}` });
    toast(`已删除 ${store} / ${key}`, 'ok');
  } catch (err) { log(err.message, 'error'); toast(err.message, 'error'); }
}

/* ---------------- 持有连接（阻塞源） ---------------- */

async function onHoldToggle() {
  if ($('#hold-toggle').checked) await acquireHold();
  else releaseHold('用户取消持有');
}

async function acquireHold() {
  try {
    heldDb = await openPlainDb(DEMO_DB_NAME);
  } catch (err) {
    $('#hold-toggle').checked = false;
    $('#hold-status').textContent = '打开失败：' + err.message + '（请先播种）';
    log('持有连接失败：' + err.message, 'error');
    toast('演示库不存在，请先初始化', 'error');
    return;
  }
  $('#hold-status').innerHTML = `持有中：<code>${DEMO_DB_NAME}</code> v${heldDb.version}，仓 ${[...heldDb.objectStoreNames].join('、')}`;
  registry.setConnections([{
    db: DEMO_DB_NAME, version: heldDb.version, stores: [...heldDb.objectStoreNames], purpose: 'writer-hold', since: Date.now(),
  }]);
  heldDb.addEventListener('versionchange', onHeldVersionChange);
  log(`已持有 ${DEMO_DB_NAME} v${heldDb.version} 连接（writer-hold），可阻塞检查器的升级/删库请求`, 'warn');
  toast('连接已持有：现在去检查器点升级或删除数据库', 'ok', 4200);
}

function releaseHold(reason = '手动放行') {
  if (heldDb) {
    try { heldDb.close(); } catch { /* ignore */ }
    log(`已关闭持有的连接（${reason}）`, 'event');
    heldDb = null;
  }
  registry.setConnections([]);
  $('#hold-status').textContent = '未持有连接';
  $('#w-remote-banner').classList.add('hidden');
  registry.post({ type: 'released', db: DEMO_DB_NAME });
}

function onHeldVersionChange(event) {
  const newVersion = event.newVersion;
  log(`持有连接收到 versionchange（newVersion=${newVersion === null ? 'null=删库' : newVersion}）`, 'warn');
  if ($('#hold-policy').value === 'auto') {
    releaseHold('策略=自动关闭放行');
    return;
  }
  showRemoteBanner({ operation: newVersion === null ? 'delete' : 'upgrade', version: newVersion });
}

function showRemoteBanner(msg = {}) {
  const banner = $('#w-remote-banner');
  banner.classList.remove('hidden');
  const action = msg.operation === 'delete' ? '删除数据库' : msg.version ? `升级到 v${msg.version}` : '升级数据库';
  banner.innerHTML = `<span>检查器标签正在请求${action}，本标签持有的连接正在阻塞它（策略=保持阻塞）。</span>
    <button class="btn btn-sm btn-warn" id="w-banner-release" type="button" style="margin-left:12px">关闭连接并放行</button>`;
  $('#w-banner-release').addEventListener('click', () => releaseHold('响应阻塞请求，手动放行'));
}

/* ---------------- 本标签发起升级 / 删库（blocked UI） ---------------- */

function startDbOperation(kind) {
  // 自己的持有连接会阻塞自己的请求：先释放本地持有，阻塞来源留给检查器标签。
  if (heldDb) releaseHold('发起本标签库操作前先释放本地持有');

  let targetVersion = null;
  if (kind === 'upgrade') {
    // 取当前版本：优先打开一个短连接读取。
    openPlainDb(DEMO_DB_NAME).then((db) => {
      targetVersion = db.version + 1;
      db.close();
      doStart(kind, targetVersion);
    }).catch((err) => { log('升级前读取版本失败：' + err.message, 'error'); toast('演示库不存在，请先播种', 'error'); });
  } else {
    doStart(kind, null);
  }
}

function doStart(kind, targetVersion) {
  if (activeWait && !activeWait.done) {
    toast('已有等待中的操作', 'warn');
    return;
  }
  const op = { id: `w-wait-${Date.now()}`, kind, cancelled: false, done: false, targetVersion, request: null };
  activeWait = op;
  hidePanel();
  log(`写入标签发起 ${kind === 'delete' ? 'deleteDatabase' : `open(v${targetVersion})`}：${DEMO_DB_NAME}`, 'event');

  if (kind === 'delete') {
    const req = indexedDB.deleteDatabase(DEMO_DB_NAME);
    op.request = req;
    req.onblocked = () => { log('deleteDatabase 被阻塞', 'warn'); if (!op.cancelled) showPanel(op); };
    req.onsuccess = () => {
      op.done = true; clearTimer(); hidePanel(); activeWait = null;
      log('deleteDatabase 成功：演示库已删除', 'ok');
      registry.post({ type: 'db-deleted', db: DEMO_DB_NAME });
      toast('演示数据库已删除', 'ok');
      refreshStoreOptions(); refreshCounts();
    };
    req.onerror = () => { op.done = true; clearTimer(); log('deleteDatabase 失败：' + (req.error?.message || req.error?.name), 'error'); activeWait = null; };
  } else {
    const req = indexedDB.open(DEMO_DB_NAME, targetVersion);
    op.request = req;
    req.onupgradeneeded = (event) => {
      applyUpgrade(req.result, event.oldVersion, req.transaction);
      log(`升级迁移：oldVersion=${event.oldVersion} → ${event.newVersion}`, 'event');
    };
    req.onblocked = () => { log(`open(v${targetVersion}) 被阻塞`, 'warn'); if (!op.cancelled) showPanel(op); };
    req.onsuccess = () => {
      op.done = true; clearTimer(); hidePanel(); activeWait = null;
      const v = req.result.version;
      req.result.close();
      log(`升级成功：演示库现在 v${v}`, 'ok');
      registry.post({ type: 'upgrade-done', db: DEMO_DB_NAME, version: v });
      toast(`已升级到 v${v}`, 'ok');
      refreshStoreOptions(); refreshCounts();
    };
    req.onerror = () => { op.done = true; clearTimer(); log('升级失败：' + (req.error?.message || req.error?.name), 'error'); activeWait = null; };
  }
}

function showPanel(op) {
  $('#w-blocked-panel').classList.remove('hidden');
  $('#w-blocked-operation').textContent =
    `操作：${op.kind === 'delete' ? '删除数据库 ' + DEMO_DB_NAME : `升级 ${DEMO_DB_NAME} 到 v${op.targetVersion}`} —— blocked，等待其它标签关闭连接。`;
  renderBlockerSources();
  clearTimer();
  blockerTimer = setInterval(renderBlockerSources, 1000);
}

function renderBlockerSources() {
  if (!activeWait) return;
  const blockers = findBlockerPeers(registry.snapshot(), DEMO_DB_NAME, registry.tabId);
  $('#w-blocker-sources').innerHTML = blockerSourceRows(blockers).map((r) => r.html).join('') +
    `<p class="muted" style="font-size:11.5px;margin:8px 2px 0">阻塞来源来自同源标签心跳登记的推断；若检查器已按默认策略自动关闭连接，阻塞可能已瞬间解除。</p>`;
}

function cancelWait() {
  const op = activeWait;
  if (!op) { hidePanel(); return; }
  op.cancelled = true;
  clearTimer();
  log('写入标签取消等待：界面不再等待，不声称操作完成', 'warn');
  const panel = $('#w-blocked-panel');
  panel.innerHTML = `
    <h3>已取消等待</h3>
    <p class="blocked-sub">浏览器内请求无法通过页面 API 中止；若阻塞连接随后关闭，请求可能在后台完成并记录到日志。</p>
    <div class="blocked-actions"><button class="btn btn-sm" type="button" id="btn-w-close-cancelled">关闭提示</button></div>`;
  $('#btn-w-close-cancelled').addEventListener('click', () => {
    panel.classList.add('hidden');
    restorePanelMarkup();
  });
  activeWait = null;
  toast('已取消等待（未声称完成）', 'warn');
}

function restorePanelMarkup() {
  const panel = $('#w-blocked-panel');
  panel.innerHTML = `
    <h3>⚠️ 本标签的请求被阻塞（blocked）</h3>
    <p class="blocked-sub" id="w-blocked-operation">—</p>
    <div id="w-blocker-sources" data-testid="w-blocker-sources"></div>
    <div class="blocked-actions">
      <button class="btn btn-warn" id="btn-w-cancel-wait" data-testid="btn-w-cancel-wait" type="button">取消等待（不声称已完成）</button>
      <button class="btn btn-sm" id="btn-w-refresh-blockers" data-testid="btn-w-refresh-blockers" type="button">刷新阻塞来源</button>
    </div>`;
  $('#btn-w-cancel-wait').addEventListener('click', cancelWait);
  $('#btn-w-refresh-blockers').addEventListener('click', renderBlockerSources);
}

function hidePanel() {
  clearTimer();
  $('#w-blocked-panel').classList.add('hidden');
  if (!$('#w-blocked-operation')) restorePanelMarkup();
}

function clearTimer() {
  if (blockerTimer) { clearInterval(blockerTimer); blockerTimer = null; }
}
