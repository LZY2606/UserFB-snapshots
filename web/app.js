// 检查器主页面逻辑。所有数据操作都调用 src/ 下基于原生 IndexedDB 的同一套引擎，
// 不向服务器发送任何删除请求。

import {
  buildPlan,
  confirmPlan,
  deleteDatabase,
  getDatabaseInfo,
  listDatabases,
  openWithUpgrade,
  scanStore,
} from '../src/plan.mjs';
import { shortDigest } from '../src/hash.mjs';

const DEMO_DB = 'offline-demo';
const CHANNEL = 'idb-inspector-peers';
const TAB_ID = crypto.randomUUID();

const $ = (id) => document.getElementById(id);
const logEl = $('log');

function log(message) {
  const line = `${new Date().toLocaleTimeString()}  ${message}`;
  logEl.textContent = `${line}\n${logEl.textContent}`;
}

// ---------- 同源标签发现（用于指出“阻塞来源”） ----------
const peers = new Map();
let channel;
function peerBroadcast(payload) {
  channel?.postMessage({ from: TAB_ID, role: 'inspector', ...payload });
}
function startPeers() {
  channel = new BroadcastChannel(CHANNEL);
  channel.onmessage = (event) => {
    const msg = event.data;
    if (!msg || msg.from === TAB_ID) return;
    if (msg.type === 'ping' || msg.type === 'hello') {
      peers.set(msg.from, { ...msg, lastSeen: Date.now() });
      if (msg.type === 'ping') peerBroadcast({ type: 'hello', holdsConnection: false });
    } else if (msg.type === 'leave') {
      peers.delete(msg.from);
    }
    renderPeers();
  };
  peerBroadcast({ type: 'hello', holdsConnection: false });
  setInterval(() => {
    peerBroadcast({ type: 'ping', holdsConnection: false });
    const cutoff = Date.now() - 5000;
    for (const [id, peer] of peers) {
      if (peer.lastSeen < cutoff) peers.delete(id);
    }
    renderPeers();
  }, 2000);
  window.addEventListener('beforeunload', () => peerBroadcast({ type: 'leave' }));
}
function renderPeers() {
  const holders = [...peers.values()].filter((p) => p.holdsConnection);
  if (peers.size === 0) {
    $('peers').innerHTML = '<span class="hint">当前只有本标签。</span>';
    return;
  }
  $('peers').innerHTML = [...peers.values()]
    .map(
      (p) =>
        `<div><span class="pill ${p.holdsConnection ? 'on' : 'off'}">` +
        `${p.role}${p.holdsConnection ? ' · 持有连接' : ''}</span> ` +
        `<code>${p.from.slice(0, 8)}</code></div>`,
    )
    .join('');
  return holders;
}
function blockingSources() {
  return [...peers.values()].filter((p) => p.holdsConnection);
}

// ---------- 演示数据库 ----------
function openRaw(name, version, upgrade) {
  return new Promise((resolve, reject) => {
    const req = indexedDB.open(name, version);
    req.onupgradeneeded = () => upgrade?.(req.result, req.transaction);
    req.onsuccess = () => resolve(req.result);
    req.onerror = () => reject(req.error);
  });
}

async function initDemoDB() {
  const all = await listDatabases();
  const exists = all.some((d) => d.name === DEMO_DB);
  let db;
  if (!exists) {
    db = await openRaw(DEMO_DB, 1, (d, tx) => {
      if (!d.objectStoreNames.contains('sessions')) d.createObjectStore('sessions');
      if (!d.objectStoreNames.contains('logs')) d.createObjectStore('logs');
      const sessions = tx.objectStore('sessions');
      sessions.put({ session: 'a', note: '测试会话 A', updatedAt: 'v1' }, 'a');
      sessions.put({ session: 'c', note: '保留会话 C' }, 'c');
    });
    db.close();
  } else {
    // 已存在则不指定版本打开，避免对高版本库触发 VersionError；幂等补回种子键。
    db = await openRaw(DEMO_DB);
    if (!db.objectStoreNames.contains('sessions')) {
      db.close();
      throw new Error('现有演示库缺少 sessions 对象仓，请先“删除整个数据库”再初始化。');
    }
    await new Promise((resolve, reject) => {
      const tx = db.transaction('sessions', 'readwrite');
      tx.objectStore('sessions').put({ session: 'a', note: '测试会话 A', updatedAt: 'v1' }, 'a');
      tx.objectStore('sessions').put({ session: 'c', note: '保留会话 C' }, 'c');
      tx.oncomplete = resolve;
      tx.onerror = () => reject(tx.error);
      tx.onabort = () => reject(tx.error);
    });
    db.close();
  }
  log(`已初始化演示库 ${DEMO_DB}（对象仓 sessions / logs，种子键 a、c）`);
  await refreshMeta();
}

async function refreshMeta() {
  const all = await listDatabases();
  const dbSelect = $('db-select');
  dbSelect.innerHTML = '';
  for (const info of all) {
    const opt = document.createElement('option');
    opt.value = info.name;
    opt.textContent = `${info.name}（v${info.version}）`;
    if (info.name === DEMO_DB) opt.selected = true;
    dbSelect.appendChild(opt);
  }
  if (!all.some((d) => d.name === DEMO_DB)) {
    const opt = document.createElement('option');
    opt.value = DEMO_DB;
    opt.textContent = `${DEMO_DB}（尚未创建）`;
    dbSelect.appendChild(opt);
    dbSelect.value = DEMO_DB;
    $('db-meta').textContent = '演示库尚未创建，请先点“初始化 / 重置演示库”。';
    $('store-select').innerHTML = '';
    return;
  }
  await refreshStores();
}

async function refreshStores() {
  const dbName = $('db-select').value;
  const info = await getDatabaseInfo(dbName);
  $('db-meta').textContent =
    `数据库：${info.name}\n版本：${info.version}\n对象仓：${[...info.storeNames].join(', ') || '（无）'}`;
  const storeSelect = $('store-select');
  storeSelect.innerHTML = '';
  for (const name of info.storeNames) {
    const opt = document.createElement('option');
    opt.value = name;
    opt.textContent = name;
    storeSelect.appendChild(opt);
  }
  if (info.storeNames.contains('sessions')) storeSelect.value = 'sessions';
}

async function refreshRows() {
  const dbName = $('db-select').value;
  const storeName = $('store-select').value;
  if (!storeName) return;
  const { rows } = await scanStore(dbName, storeName);
  const tbody = $('data-rows');
  tbody.innerHTML = '';
  for (const row of rows) {
    const tr = document.createElement('tr');
    tr.innerHTML = `<td><code>${row.key}</code></td><td><code>${JSON.stringify(row.value)}</code></td>`;
    tbody.appendChild(tr);
  }
  log(`读取对象仓 ${storeName}，共 ${rows.length} 条记录`);
}

// ---------- 条件与预览 ----------
function readCondition() {
  const type = $('cond-type').value;
  if (type === 'all') return { type: 'all' };
  if (type === 'keys') {
    const values = $('cond-keys').value
      .split(',')
      .map((s) => s.trim())
      .filter(Boolean);
    if (values.length === 0) throw new Error('精确键条件至少需要一个键');
    return { type: 'keys', values };
  }
  const condition = { type: 'range' };
  const lower = $('range-lower').value.trim();
  const upper = $('range-upper').value.trim();
  if (lower) condition.lower = lower;
  if (upper) condition.upper = upper;
  condition.lowerOpen = $('range-lower-open').checked;
  condition.upperOpen = $('range-upper-open').checked;
  if (condition.lower === undefined && condition.upper === undefined) {
    throw new Error('键范围条件至少需要一个边界');
  }
  return condition;
}

let currentPlan = null;

function renderPlan(plan) {
  $('plan-empty').classList.add('hidden');
  $('plan-view').classList.remove('hidden');
  $('plan-time').textContent = plan.createdAt;
  $('plan-version').textContent = String(plan.versionAtPreview);
  $('plan-count').textContent = String(plan.entries.length);
  const tbody = $('plan-rows');
  tbody.innerHTML = '';
  for (const entry of plan.entries) {
    const tr = document.createElement('tr');
    tr.innerHTML = `<td><code>${entry.keyText}</code></td><td><code>${shortDigest(entry.digest)}…</code></td>`;
    tbody.appendChild(tr);
  }
}

function showOutcome(kind, html) {
  const el = $('plan-outcome');
  el.className = `banner ${kind}`;
  el.innerHTML = html;
  el.classList.remove('hidden');
}

async function onBuildPlan() {
  try {
    const condition = readCondition();
    currentPlan = await buildPlan({
      dbName: $('db-select').value,
      storeName: $('store-select').value,
      condition,
    });
    renderPlan(currentPlan);
    $('plan-outcome').classList.add('hidden');
    log(`生成预览：版本 ${currentPlan.versionAtPreview}，待删键 ${currentPlan.entries.length} 个`);
  } catch (error) {
    log(`预览失败：${error.message}`);
    alert(error.message);
  }
}

async function onConfirm() {
  if (!currentPlan) return;
  log('开始确认：先重验版本与值摘要，通过才在单个事务内删除…');
  const outcome = await confirmPlan(currentPlan);
  if (outcome.status === 'deleted') {
    showOutcome(
      'ok',
      `<div>✅ 已在<strong>同一个读写事务</strong>内删除 ${outcome.result.deleted.length} 个键：` +
        `<code>${outcome.result.deleted.join('</code>, <code>')}</code>。` +
        `预览之后新增的计划外键未受影响。</div>`,
    );
    log(`清除完成：${outcome.result.deleted.join(', ')}`);
    currentPlan = null;
    $('plan-view').classList.add('hidden');
    $('plan-empty').classList.remove('hidden');
    await refreshRows();
    return;
  }
  if (outcome.status === 'rejected') {
    const v = outcome.verification;
    const detail = v.details
      .map((d) => `<li><code>${d.kind}</code> ${d.keyText ? `键 <code>${d.keyText}</code>` : ''}</li>`)
      .join('');
    showOutcome(
      'bad',
      `<div>⛔ 已停止，未删除任何数据。原因：<strong>${v.reason}</strong><br>${v.message}<ul>${detail}</ul>` +
        `请重新生成预览后再确认（不会沿用旧计划扩大删除范围）。</div>`,
    );
    log(`重验拦截：${v.reason}，未删除任何记录`);
    return;
  }
  showOutcome('bad', `<div>⛔ 事务失败，已整体回滚，不存在半删结果。<br>${outcome.error}</div>`);
  log(`事务失败并回滚：${outcome.error}`);
}

// ---------- 阻塞提示与取消 ----------
function showBlock(reason) {
  const sources = blockingSources();
  $('block-reason').textContent = reason;
  $('block-sources').innerHTML =
    sources.length > 0
      ? sources.map((p) => `<li>标签 <code>${p.from.slice(0, 8)}</code>（${p.role}）正持有数据库连接</li>`).join('')
      : '<li>未通过心跳发现持有者，可能是尚未上报的同源标签。</li>';
  $('block-banner').classList.remove('hidden');
}
function hideBlock() {
  $('block-banner').classList.add('hidden');
}
let activeCancellable = null;

async function onUpgrade() {
  const dbName = $('db-select').value;
  const info = await getDatabaseInfo(dbName);
  const handle = openWithUpgrade(dbName, info.version + 1, {
    onBlocked: () => {
      showBlock(`升级到 v${info.version + 1} 被其它标签的连接阻塞`);
      log(`升级被阻塞，等待连接释放…`);
    },
  });
  activeCancellable = handle;
  try {
    const db = await handle.dbPromise;
    db.close();
    hideBlock();
    log(`数据库已升级到 v${info.version + 1}`);
    await refreshMeta();
  } catch (error) {
    hideBlock();
    log(error.cancelled ? `已取消升级等待：${error.message}` : `升级失败：${error.message}`);
  } finally {
    activeCancellable = null;
  }
}

async function onDeleteDatabase() {
  const dbName = $('db-select').value;
  if (!confirm(`确认删除整个数据库 ${dbName}？若其它标签持有连接将进入阻塞等待。`)) return;
  const handle = deleteDatabase(dbName, {
    onBlocked: () => {
      showBlock(`删除数据库 ${dbName} 被其它标签的连接阻塞`);
      log('删库被阻塞，等待连接释放…');
    },
  });
  activeCancellable = handle;
  try {
    await handle.promise;
    hideBlock();
    log(`数据库 ${dbName} 已删除`);
    currentPlan = null;
    await refreshMeta();
  } catch (error) {
    hideBlock();
    log(error.cancelled ? `已取消删库等待：${error.message}` : `删库失败：${error.message}`);
  } finally {
    activeCancellable = null;
  }
}

// ---------- 绑定 ----------
function bind() {
  $('open-writer').addEventListener('click', () => window.open('./writer.html', '_blank', 'noopener'));
  $('init-db').addEventListener('click', () => initDemoDB().catch((e) => log(e.message)));
  $('refresh-meta').addEventListener('click', () => refreshMeta().catch((e) => log(e.message)));
  $('refresh-rows').addEventListener('click', () => refreshRows().catch((e) => log(e.message)));
  $('db-select').addEventListener('change', () => refreshStores().catch((e) => log(e.message)));
  $('cond-type').addEventListener('change', () => {
    const type = $('cond-type').value;
    $('cond-keys-row').classList.toggle('hidden', type !== 'keys');
    $('cond-range-row').classList.toggle('hidden', type !== 'range');
  });
  $('build-plan').addEventListener('click', () => onBuildPlan());
  $('confirm-delete').addEventListener('click', () => onConfirm().catch((e) => log(e.message)));
  $('discard-plan').addEventListener('click', () => {
    currentPlan = null;
    $('plan-view').classList.add('hidden');
    $('plan-empty').classList.remove('hidden');
    $('plan-outcome').classList.add('hidden');
    log('已放弃当前预览');
  });
  $('upgrade-db').addEventListener('click', () => onUpgrade().catch((e) => log(e.message)));
  $('delete-db').addEventListener('click', () => onDeleteDatabase().catch((e) => log(e.message)));
  $('block-cancel').addEventListener('click', () => {
    if (activeCancellable?.cancel()) log('已请求取消等待，数据未被删除或升级');
  });
}

startPeers();
bind();
refreshMeta().catch((e) => log(e.message));
