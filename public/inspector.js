/**
 * inspector.js —— 存储检查器页面控制器。
 * 所有浏览器存储操作都在这里通过原生 IndexedDB 完成；没有任何对后端的删除请求。
 */

import {
  DEMO_DB_NAME,
  createPlan,
  revalidatePlan,
  readEntries,
  deletePlanInTransaction,
  verifyDeletion,
  digestValue,
  keyId,
  describeCondition,
  extractSessionIds,
  shortDigest,
  displayKey,
  normalizeCondition,
} from './core.js';
import { createPeerRegistry, findBlockerPeers, blockerSourceRows, escapeHtml, shortId } from './peer.js';
import { seedDemoDatabase, openPlainDb, applyUpgrade } from './demo.js';
import { $, createLogger, createToast, withBusy } from './ui.js';

const log = createLogger($('#log-list'));
const toast = createToast($('#toast-host'));

const state = {
  registry: null,
  dbList: [],
  db: null,          // 本页持有的连接（生成预览后用于 versionchange 感知）
  dbName: null,
  storeName: null,
  entries: [],
  plan: null,
  planStatus: 'none', // none | ready | stale | committed | failed
  activeWait: null,  // 阻塞演练操作控制器
  blockerTimer: null,
};

/* ------------------------------------------------------------------ */
/* 初始化与控件绑定                                                      */
/* ------------------------------------------------------------------ */

function init() {
  $('#origin-text').textContent = location.origin;
  state.registry = createPeerRegistry({ role: 'inspector', label: '检查器' });
  // 显示名与登记/阻塞来源使用同一个 registry.tabId，便于跨标签核对。
  state.registry.setLabel(`检查器 #${shortId(state.registry.tabId)}`);
  $('#tab-id-text').textContent = '#' + shortId(state.registry.tabId);
  state.registry.subscribe(handlePeerMessage);

  bindControls();
  renderPeers(state.registry.snapshot());

  log('检查器已加载：清除协议 = 冻结计划 → 确认重验 → 单事务精确删除；后端无删除接口', 'ok');
  refreshDbList()
    .then(async () => {
      const demoOption = [...$('#db-select').options].find((o) => o.value === DEMO_DB_NAME);
      const demoMissing = !!demoOption && demoOption.textContent.includes('尚未创建');
      // 首次打开且同源下确实没有演示库时，自动播种固定样例（只写本应用自有库）。
      if (demoMissing && typeof indexedDB.databases === 'function') {
        log('首次打开且未发现演示库，自动播种固定演示数据', 'event');
        await onSeed();
        return;
      }
      const preferred = $('#db-select').value || DEMO_DB_NAME;
      await selectDb(preferred);
    })
    .catch((err) => log('初始加载库列表失败：' + err.message, 'error'));
}

function bindControls() {
  $('#btn-seed').addEventListener('click', onSeed);
  $('#btn-open-writer').addEventListener('click', openWriterTab);
  $('#btn-refresh-dbs').addEventListener('click', () => refreshDbList().then(() => toast('库列表已刷新', 'ok')));
  $('#db-select').addEventListener('change', (e) => selectDb(e.target.value).catch((err) => showFatal(err)));
  $('#store-select').addEventListener('change', (e) => selectStore(e.target.value));
  $('#condition-type').addEventListener('change', syncConditionFields);
  $('#condition-session').addEventListener('change', () => {});
  $('#btn-preview').addEventListener('click', onGeneratePreview);
  $('#btn-confirm-delete').addEventListener('click', () => runConfirmDelete(false));
  $('#btn-retry-delete').addEventListener('click', () => runConfirmDelete(true));
  $('#btn-regenerate').addEventListener('click', onGeneratePreview);
  $('#fault-toggle').addEventListener('change', syncFaultKey);
  $('#btn-cancel-wait').addEventListener('click', cancelBlockingWait);
  $('#btn-refresh-blockers').addEventListener('click', renderBlockerSources);
  $('#btn-upgrade-db').addEventListener('click', () => startBlockingOperation('upgrade').catch(showFatal));
  $('#btn-delete-db').addEventListener('click', () => startBlockingOperation('delete').catch(showFatal));

  // 结果面板内的「重新生成预览」委托（渲染后才存在）。
  $('#result-panel').addEventListener('click', (e) => {
    if (e.target.closest('[data-action="regenerate"]')) onGeneratePreview();
  });
}

function showFatal(err) {
  log(err?.stack || err?.message || String(err), 'error');
  toast(err?.message || String(err), 'error', 5000);
}

/* ------------------------------------------------------------------ */
/* Peer 消息                                                            */
/* ------------------------------------------------------------------ */

function handlePeerMessage(msg) {
  if (!msg || typeof msg !== 'object') return;
  if (msg.type === 'peers') {
    renderPeers(msg.peers || []);
    if (!$('#blocked-panel').classList.contains('hidden')) renderBlockerSources();
    return;
  }
  switch (msg.type) {
    case 'blocked':
      log(`对端标签 #${shortId(msg.from)} 发起${msg.operation === 'delete' ? '删除数据库' : '升级数据库'} ${msg.db} 时遇到 blocked`, 'warn');
      break;
    case 'data-changed':
      log(`写入标签 #${shortId(msg.from)} 报告数据变化：${msg.change || '已写入'}`, 'event');
      if (state.db && state.dbName === msg.db) refreshOverview().catch(() => {});
      break;
    case 'upgrade-done':
      log(`对端标签报告升级完成：${msg.db} → v${msg.version}`, 'ok');
      refreshDbList();
      if (state.plan && state.plan.dbName === msg.db && state.planStatus === 'ready') {
        markPlanStale(`另一个标签已把数据库升级到 v${msg.version}，而预览记录的是 v${state.plan.dbVersion}；版本不一致，旧计划作废`);
      }
      break;
    case 'db-deleted':
      log(`对端报告数据库 ${msg.db} 已删除`, 'warn');
      if (state.plan && state.plan.dbName === msg.db) markPlanStale('演示数据库已被另一个标签删除，旧计划作废');
      closeHeldDb('对端删库');
      refreshDbList();
      break;
    case 'released':
    case 'connection-released':
      log(`对端标签 #${shortId(msg.from)} 已关闭连接并放行`, 'event');
      break;
    case 'bye':
      renderPeers(state.registry.snapshot());
      break;
    default:
      break;
  }
}

function renderPeers(peers) {
  const list = $('#peer-list');
  if (!peers.length) {
    list.innerHTML = '<li class="peer-empty">暂无其它标签登记（本标签心跳正常）。</li>';
    return;
  }
  list.innerHTML = peers
    .map((p) => {
      const conns = (p.connections || [])
        .map((c) => `v${c.version} ${escapeHtml(c.db)}（${escapeHtml(c.purpose)}）`)
        .join('；');
      const isSelf = p.tabId === state.registry.tabId;
      return `<li class="peer-item" data-testid="peer-item" data-tab="${escapeHtml(p.tabId)}">
        <div class="peer-head">
          <span class="role-badge role-${p.role}">${p.role === 'writer' ? '写入标签' : '检查器'}</span>
          <strong>${escapeHtml(p.label)}</strong>
          <code>#${escapeHtml(shortId(p.tabId))}</code>
          ${isSelf ? '<span class="badge badge-accent" style="padding:1px 8px">本标签</span>' : ''}
        </div>
        <div class="peer-conn">${conns ? '连接：' + conns : '未持有 IDB 连接'}</div>
      </li>`;
    })
    .join('');
}

/* ------------------------------------------------------------------ */
/* 库 / 仓 / 键概览                                                     */
/* ------------------------------------------------------------------ */

async function refreshDbList() {
  let dbs = [];
  try {
    if (typeof indexedDB.databases === 'function') dbs = await indexedDB.databases();
  } catch (err) {
    log('indexedDB.databases() 调用失败：' + err.message, 'warn');
  }
  state.dbList = (dbs || []).filter((d) => d && d.name).map((d) => ({ name: d.name, version: Number(d.version) || 0 }));
  if (!state.dbList.some((d) => d.name === DEMO_DB_NAME)) {
    state.dbList.push({ name: DEMO_DB_NAME, version: 0, missing: true });
  }
  const select = $('#db-select');
  const current = select.value || (state.dbName || DEMO_DB_NAME);
  select.innerHTML = state.dbList
    .map((d) => `<option value="${escapeHtml(d.name)}">${escapeHtml(d.name)} — v${d.version}${d.missing ? '（尚未创建，请先初始化）' : ''}${d.name === DEMO_DB_NAME ? ' ★演示库' : ''}</option>`)
    .join('');
  if ([...select.options].some((o) => o.value === current)) select.value = current;
  else select.value = DEMO_DB_NAME;
  return state.dbList;
}

async function selectDb(name) {
  if (!name) return;
  closeHeldDb('切换数据库');
  state.dbName = name;
  $('#db-version-hint').textContent = '';
  let db;
  try {
    db = await openPlainDb(name);
  } catch (err) {
    $('#db-current-version').textContent = '—';
    $('#store-select').innerHTML = '<option value="">（无法打开）</option>';
    $('#store-key-count').textContent = '—';
    renderOverview([]);
    if (name === DEMO_DB_NAME) {
      $('#db-version-hint').textContent = '演示库尚未创建，请先点击「初始化 / 重置演示数据」。';
      log(`打开 ${name} 失败：${err.message}（请先初始化演示数据）`, 'warn');
    } else {
      log(`打开 ${name} 失败：${err.message}`, 'error');
    }
    return;
  }
  state.db = db;
  $('#db-current-version').textContent = String(db.version);
  $('#db-version-hint').textContent = `连接已打开（${name}）；本页会监听 versionchange。`;

  const storeSelect = $('#store-select');
  const stores = [...db.objectStoreNames];
  storeSelect.innerHTML = stores.length
    ? stores.map((s) => `<option value="${escapeHtml(s)}">${escapeHtml(s)}</option>`).join('')
    : '<option value="">（该库没有对象仓）</option>';

  registerConnections();
  db.addEventListener('versionchange', onHeldVersionChange);
  db.addEventListener('close', () => {
    if (state.db === db) {
      state.db = null;
      registerConnections();
    }
  });

  // 切换库后旧计划一律作废。
  resetPlanView();
  state.storeName = stores[0] || null;
  if (state.storeName) await selectStore(state.storeName);
  else renderOverview([]);
  log(`已选择库 ${name}（v${db.version}），对象仓：${stores.join('、') || '无'}`);
}

async function selectStore(name) {
  state.storeName = name || null;
  resetPlanView();
  if (!state.db || !name) {
    renderOverview([]);
    return;
  }
  await refreshOverview();
  const ids = extractSessionIds(state.entries.map((e) => e.key));
  const sessionSelect = $('#condition-session');
  const currentSession = sessionSelect.value;
  sessionSelect.innerHTML = ids.length
    ? ids.map((id) => `<option value="${escapeHtml(id)}">${escapeHtml(id)}</option>`).join('')
    : '<option value="">（未发现 session:&lt;id&gt;: 键）</option>';
  if ([...sessionSelect.options].some((o) => o.value === currentSession)) sessionSelect.value = currentSession;
  else if (ids.length) sessionSelect.value = ids[0];
  syncConditionFields();
}

async function refreshOverview() {
  if (!state.db || !state.storeName) return [];
  const entries = await readEntries(state.db, state.storeName);
  state.entries = entries;
  $('#store-key-count').textContent = String(entries.length);
  await renderOverview(entries);
  return entries;
}

async function renderOverview(entries) {
  const tbody = $('#overview-table tbody');
  if (!entries.length) {
    tbody.innerHTML = '<tr><td colspan="3" class="empty-note">该仓为空（或尚未读取）</td></tr>';
    return;
  }
  const rows = [];
  for (const e of entries) {
    let digest = '';
    try {
      digest = await digestValue(e.value);
    } catch {
      digest = '—';
    }
    rows.push(`<tr>
      <td class="key-cell">${escapeHtml(displayKey(e.key))}</td>
      <td>${escapeHtml(summarize(e.value))}</td>
      <td class="digest-cell" title="${escapeHtml(digest)}">${escapeHtml(shortDigest(digest))}</td>
    </tr>`);
  }
  tbody.innerHTML = rows.join('');
}

function summarize(value) {
  try {
    const text = typeof value === 'string' ? value : JSON.stringify(value);
    return text && text.length > 90 ? text.slice(0, 87) + '…' : String(text ?? '');
  } catch {
    return String(value);
  }
}

function registerConnections() {
  if (!state.registry) return;
  if (state.db && state.dbName) {
    state.registry.setConnections([
      {
        db: state.dbName,
        version: state.db.version,
        stores: [...state.db.objectStoreNames],
        purpose: 'inspector-preview',
        since: Date.now(),
      },
    ]);
  } else {
    state.registry.setConnections([]);
  }
}

function closeHeldDb(reason = '') {
  if (state.db) {
    try {
      state.db.close();
    } catch {
      /* ignore */
    }
    log(`关闭检查器持有的连接${reason ? '（' + reason + '）' : ''}`);
    state.db = null;
    registerConnections();
  }
}

/* ------------------------------------------------------------------ */
/* 条件表单                                                             */
/* ------------------------------------------------------------------ */

function syncConditionFields() {
  const kind = $('#condition-type').value;
  $('#field-prefix').classList.toggle('hidden', kind !== 'prefix');
  $('#field-session').classList.toggle('hidden', kind !== 'session');
  $('#field-exact').classList.toggle('hidden', kind !== 'exact');
  $('#field-range-row').classList.toggle('hidden', kind !== 'range');
}

function readCondition() {
  const kind = $('#condition-type').value;
  if (kind === 'prefix') return normalizeCondition({ kind, prefix: $('#condition-prefix').value });
  if (kind === 'session') return normalizeCondition({ kind, sessionId: $('#condition-session').value });
  if (kind === 'exact') {
    const keys = $('#condition-exact').value
      .split(/[\n,，;；\t]+/)
      .map((s) => s.trim())
      .filter(Boolean);
    return normalizeCondition({ kind, keys });
  }
  if (kind === 'range') {
    return normalizeCondition({
      kind,
      lower: $('#condition-lower').value,
      upper: $('#condition-upper').value,
      upperInclusive: $('#range-upper-inclusive').checked,
    });
  }
  return normalizeCondition({ kind: 'all' });
}

function syncFaultKey() {
  const enabled = $('#fault-toggle').checked;
  const select = $('#fault-key');
  select.disabled = !enabled || !state.plan || state.plan.items.length === 0;
}

function fillFaultKeys(plan) {
  const select = $('#fault-key');
  select.innerHTML = plan.items
    .map((it, i) => `<option value="${escapeHtml(it.keyId)}">${i + 1}. ${escapeHtml(displayKey(it.key))}</option>`)
    .join('');
  // 默认在最后一个计划键处注入（对应 recovery 的 fail_on 语义可手动选 b）。
  if (plan.items.length) select.value = plan.items[plan.items.length - 1].keyId;
  syncFaultKey();
}

/* ------------------------------------------------------------------ */
/* 步骤 0：播种 / 打开写入标签                                           */
/* ------------------------------------------------------------------ */

async function onSeed() {
  await withBusy($('#btn-seed'), async () => {
    try {
      $('#seed-status').textContent = '播种中…';
      log('开始初始化/重置演示数据（固定种子：s1 三个事件、s2 两个事件、kv.a/kv.b）');
      await seedDemoDatabase({ onLog: (m) => log(m, 'ok') });
      $('#seed-status').textContent = '演示数据已就绪 · ' + new Date().toLocaleTimeString('zh-CN', { hour12: false });
      await refreshDbList();
      $('#db-select').value = DEMO_DB_NAME;
      await selectDb(DEMO_DB_NAME);
      state.registry.post({ type: 'data-changed', db: DEMO_DB_NAME, change: '检查器初始化/重置了演示数据' });
      toast('演示数据已初始化', 'ok');
    } catch (err) {
      $('#seed-status').textContent = '播种失败';
      showFatal(err);
      toast('播种失败：' + err.message, 'error');
    }
  });
}

function openWriterTab() {
  const win = window.open('./writer.html', 'idb-inspector-writer', 'width=1020,height=880');
  if (!win) {
    toast('弹窗被浏览器拦截，请点击顶栏「写入标签页 ↗」在新标签打开', 'warn', 6000);
    log('window.open 被拦截；用户需手动打开 writer.html', 'warn');
  } else {
    log('已打开第二个写入标签（writer.html）', 'event');
    toast('写入标签已打开，可在其中制造变化', 'ok');
  }
}

/* ------------------------------------------------------------------ */
/* 步骤 3→4：生成预览计划                                               */
/* ------------------------------------------------------------------ */

async function onGeneratePreview() {
  await withBusy($('#btn-preview'), async () => {
    try {
      const name = $('#db-select').value;
      const store = $('#store-select').value;
      if (!name) throw new Error('请先选择数据库');
      if (!store) throw new Error('请先选择对象仓');
      if (!state.db || state.dbName !== name) await selectDb(name);
      if (!state.db.objectStoreNames.contains(store)) throw new Error(`库 ${name} 中不存在仓 ${store}`);

      const condition = readCondition();
      if (condition.kind === 'exact' && condition.keys.length === 0) {
        throw new Error('精确键条件为空，请输入至少一个键');
      }
      if (condition.kind === 'prefix' && !condition.prefix) throw new Error('前缀条件不能为空');
      if (condition.kind === 'session' && !condition.sessionId) throw new Error('请选择测试会话 id');

      log(`生成预览：${name} v${state.db.version} / 仓 ${store} / 条件：${describeCondition(condition)}`);
      const entries = await readEntries(state.db, store);
      state.entries = entries;
      renderOverview(entries);

      const plan = await createPlan({
        dbName: name,
        dbVersion: state.db.version, // 冻结当时数据库版本
        storeName: store,
        condition,
        entries,
      });
      state.plan = plan;
      state.planStatus = 'ready';
      renderPlan(plan);
      fillFaultKeys(plan);
      $('#btn-confirm-delete').disabled = plan.items.length === 0;
      $('#btn-retry-delete').disabled = true;
      log(`预览计划已冻结：${plan.planId}｜版本 v${plan.dbVersion}｜精确键 ${plan.items.length} 个｜摘要算法 SHA-256`, 'ok');
      if (plan.items.length === 0) {
        toast('条件未匹配任何键：没有可删除项', 'warn');
      } else {
        toast(`预览完成：冻结 ${plan.items.length} 个精确键，请去写入标签制造变化`, 'ok', 4200);
      }
    } catch (err) {
      showFatal(err);
      toast('生成预览失败：' + err.message, 'error');
    }
  });
}

function renderPlan(plan) {
  $('#plan-empty').classList.add('hidden');
  $('#plan-body').classList.remove('hidden');
  $('#plan-id').textContent = plan.planId;
  $('#plan-db').textContent = plan.dbName;
  $('#plan-version').textContent = 'v' + plan.dbVersion;
  $('#plan-store').textContent = plan.storeName;
  $('#plan-count').textContent = String(plan.items.length);
  $('#plan-condition-desc').textContent = '键条件（仅用于本次预览匹配）：' + plan.conditionDescription;
  $('#plan-tbody').innerHTML = plan.items
    .map(
      (it) => `<tr data-testid="plan-row" data-key-id="${escapeHtml(it.keyId)}">
        <td class="key-cell">${escapeHtml(displayKey(it.key))}</td>
        <td>${escapeHtml(it.summary)}</td>
        <td class="digest-cell" title="${escapeHtml(it.digest)}">${escapeHtml(shortDigest(it.digest))}<br><span class="muted">${escapeHtml(it.digest.slice(0, 16))}…</span></td>
      </tr>`,
    )
    .join('');
  setPlanStatus('ready');
  $('#result-panel').className = 'result hidden';
  $('#result-panel').dataset.state = 'idle';
  $('#result-panel').innerHTML = '';
}

function setPlanStatus(status, reason = '') {
  const chip = $('#plan-status-chip');
  chip.className = 'badge ' + (status === 'ready' ? 'badge-ok' : status === 'committed' ? 'badge-ok' : status === 'failed' ? 'badge-danger' : 'badge-warn');
  chip.dataset.testid = 'plan-status-chip';
  chip.textContent =
    status === 'ready'
      ? '计划有效 · 待确认'
      : status === 'stale'
        ? '计划已失效 · 需重新预览'
        : status === 'committed'
          ? '计划已执行 · 已清除'
          : status === 'failed'
            ? '删除失败 · 事务已回滚'
            : '无计划';
  if (reason) chip.title = reason;
}

function resetPlanView() {
  state.plan = null;
  state.planStatus = 'none';
  $('#plan-empty').classList.remove('hidden');
  $('#plan-body').classList.add('hidden');
  $('#result-panel').className = 'result hidden';
  $('#result-panel').innerHTML = '';
  $('#btn-confirm-delete').disabled = true;
  $('#btn-retry-delete').disabled = true;
  setPlanStatus('none');
}

function markPlanStale(reason) {
  state.planStatus = 'stale';
  setPlanStatus('stale', reason);
  $('#btn-confirm-delete').disabled = true;
  $('#btn-retry-delete').disabled = true;
  const panel = $('#result-panel');
  panel.className = 'result';
  panel.dataset.state = 'stale';
  panel.innerHTML = `
    <h3><span class="big-icon">🛑</span>预览已失效，已停下 —— 请重新生成预览</h3>
    <p>${escapeHtml(reason)}</p>
    <p>旧计划的键集合与摘要不再可信，<strong>不会</strong>按原条件重新匹配来扩大删除范围，也不会删除任何键。</p>
    <div class="actions">
      <button class="btn btn-primary btn-sm" type="button" data-action="regenerate" data-testid="btn-result-regenerate">基于当前数据重新生成预览</button>
    </div>`;
  log('计划作废：' + reason, 'error');
}

/* ------------------------------------------------------------------ */
/* 步骤 4→确认：重验 + 单事务删除                                        */
/* ------------------------------------------------------------------ */

async function runConfirmDelete(isRetry) {
  const plan = state.plan;
  if (state.confirmRunning) {
    log('已有确认流程在执行，忽略重复点击', 'warn');
    return;
  }
  if (!plan) {
    toast('请先生成清除预览', 'warn');
    return;
  }
  if (!isRetry && state.planStatus !== 'ready') {
    toast('当前计划不是有效状态，请重新预览', 'warn');
    return;
  }
  state.confirmRunning = true;

  try {
    await withBusy($('#btn-confirm-delete'), async () => {
    const panel = $('#result-panel');
    panel.className = 'result';
    panel.dataset.state = 'running';
    panel.innerHTML = `<h3><span class="spinner" style="display:inline-block;vertical-align:-2px"></span> 确认中：打开新连接，重新读取并比对版本与值摘要…</h3>
      <p>计划 ${escapeHtml(plan.planId)}｜预览版本 v${plan.dbVersion}｜冻结键 ${plan.items.length} 个｜删除只使用冻结键集合。</p>`;

    // 确认时刻新开一个无版本连接，以拿到「当前已提交版本」。
    let fresh;
    try {
      fresh = await openPlainDb(plan.dbName);
    } catch (err) {
      panel.dataset.state = 'failed';
      panel.innerHTML = `<h3>❌ 无法打开数据库进行重验</h3><p>${escapeHtml(err.message)}</p>`;
      log('确认时打开库失败：' + err.message, 'error');
      return;
    }

    let entriesNow;
    let rev;
    try {
      entriesNow = await readEntries(fresh, plan.storeName);
      rev = await revalidatePlan(plan, { dbVersion: fresh.version, entries: entriesNow });
    } catch (err) {
      fresh.close();
      panel.dataset.state = 'failed';
      panel.innerHTML = `<h3>❌ 确认前读取失败，未执行删除</h3><p>${escapeHtml(err.message)}</p>`;
      log('确认前重读失败：' + err.message, 'error');
      return;
    }

    // —— 关键闸门：版本或任一计划键摘要不符，立即停下，不删除 ——
    if (!rev.ok) {
      fresh.close();
      state.planStatus = 'stale';
      setPlanStatus('stale');
      renderStaleResult(panel, plan, rev);
      log(`重验拦截：versionOk=${rev.versionOk}(v${rev.versionExpected}→v${rev.versionActual})，摘要不符/缺失键 ${rev.changed.length} 个；未执行删除`, 'error');
      toast('重验未通过：已停止，请重新预览', 'error', 5000);
      await refreshOverview().catch(() => {});
      return;
    }

    log(`重验通过：版本仍为 v${fresh.version}；${plan.items.length} 个冻结键摘要全部一致；仓内另有 ${entriesNow.length - plan.items.length} 个计划外键不会被触碰`, 'ok');

    const faultEnabled = $('#fault-toggle').checked;
    const faultKeyId = faultEnabled ? $('#fault-key').value : null;
    panel.dataset.state = 'running';
    panel.innerHTML = `<h3>⏳ 重验通过：正在<strong>同一个 readwrite 事务</strong>内删除 ${plan.items.length} 个冻结键…</h3>
      <p>${faultKeyId ? '⚠️ 故障注入已开启：将在指定键处 abort 事务，用于验证原子回滚。' : '未启用故障注入。'}</p>`;

    const txResult = await deletePlanInTransaction(fresh, plan.storeName, plan, {
      injectAbortAtKeyId: faultKeyId || null,
      onLog: (m) => log(m, 'event'),
    });

    let afterEntries = [];
    try {
      afterEntries = await readEntries(fresh, plan.storeName);
    } catch (err) {
      log('提交后核验读取失败：' + err.message, 'warn');
    }
    const verify = verifyDeletion(plan, afterEntries);
    try {
      fresh.close();
    } catch {
      /* ignore */
    }

    if (txResult.committed) {
      state.planStatus = 'committed';
      setPlanStatus('committed');
      renderCommittedResult(panel, plan, txResult, verify);
      log(`单事务提交成功：删除 ${verify.deleted.length} 键；提交后核验全部不存在；计划外存活 ${verify.survivorsOutsidePlan.length} 键`, 'ok');
      toast('清除完成：单事务提交，精确键已删除', 'ok');
      $('#btn-retry-delete').disabled = true;
      await refreshOverview().catch(() => {});
      refreshDbList().catch(() => {});
    } else {
      state.planStatus = 'failed';
      setPlanStatus('failed');
      const digestChecks = await checkPlanDigests(plan, afterEntries);
      renderFailedResult(panel, plan, txResult, verify, digestChecks);
      log(`事务回滚：${txResult.error?.name || 'AbortError'} ${txResult.error?.message || ''}；计划键仍全部保留（${verify.stillPresent.length}/${plan.items.length}）`, 'error');
      toast('删除失败：事务已回滚，没有半删结果', 'error', 5000);
      $('#btn-retry-delete').disabled = false;
      await refreshOverview().catch(() => {});
    }
    });
  } finally {
    state.confirmRunning = false;
    // withBusy 结束会恢复按钮；这里按计划状态校正：只有 ready 才允许主确认。
    $('#btn-confirm-delete').disabled = state.planStatus !== 'ready';
  }
}

function renderStaleResult(panel, plan, rev) {
  const reasons = [];
  if (!rev.versionOk) {
    reasons.push(`<li class="reason-version">数据库版本变化：预览时 <code>v${rev.versionExpected}</code> → 确认时 <code>v${rev.versionActual}</code>。库升级后旧预览不能用于删除。</li>`);
  }
  for (const ch of rev.changed) {
    if (ch.kind === 'missing') {
      reasons.push(`<li class="reason-value">键 <code>${escapeHtml(displayKey(ch.key))}</code> 在确认时已不存在（预览值：${escapeHtml(ch.expectedSummary)}，摘要 ${escapeHtml(shortDigest(ch.expectedDigest))}）。</li>`);
    } else {
      reasons.push(`<li class="reason-value">键 <code>${escapeHtml(displayKey(ch.key))}</code> 的值已变化：${escapeHtml(ch.expectedSummary)} → ${escapeHtml(ch.actualSummary)}；摘要 ${escapeHtml(shortDigest(ch.expectedDigest))} → ${escapeHtml(shortDigest(ch.actualDigest))}。</li>`);
    }
  }
  panel.dataset.state = 'stale';
  panel.innerHTML = `
    <h3><span class="big-icon">🛑</span>校验未通过，已停止 —— 没有删除任何键</h3>
    <ul class="reason-list">${reasons.join('')}</ul>
    <p>按安全协议，本计划（${escapeHtml(plan.planId)}）作废。请在另一标签停止写入后<strong>重新生成预览</strong>；系统不会重新执行原条件来扩大删除范围。</p>
    <div class="actions">
      <button class="btn btn-primary btn-sm" type="button" data-action="regenerate" data-testid="btn-result-regenerate">重新生成预览</button>
    </div>`;
}

function renderCommittedResult(panel, plan, txResult, verify) {
  const deleted = verify.deleted.length ? verify.deleted : txResult.keys;
  panel.dataset.state = 'committed';
  panel.innerHTML = `
    <h3><span class="big-icon">✅</span>已清除：单个事务提交，删除范围与冻结计划完全一致</h3>
    <p>计划 <code>${escapeHtml(plan.planId)}</code>｜库 <code>${escapeHtml(plan.dbName)}</code>｜预览版本 v${plan.dbVersion}｜仓 <code>${escapeHtml(plan.storeName)}</code></p>
    <ul>${deleted.map((k) => `<li>已删除冻结键 <code>${escapeHtml(displayKey(k))}</code></li>`).join('')}</ul>
    <p><strong>提交后重读核验：</strong>${verify.allDeleted ? '全部计划键均已不存在 ✓' : '警告：仍有计划键存在 ✗'}</p>
    <p><strong>计划外键保持原样（${verify.survivorsOutsidePlan.length} 个，未重新跑条件、未触碰）：</strong></p>
    <ul>${verify.survivorsOutsidePlan.length ? verify.survivorsOutsidePlan.map((k) => `<li><code>${escapeHtml(displayKey(k))}</code> 仍在</li>`).join('') : '<li class="muted">（仓内已无其它键）</li>'}</ul>
    <div class="actions">
      <button class="btn btn-sm" type="button" data-action="regenerate">为下一个会话重新预览</button>
      <a class="btn btn-sm btn-ghost" href="/REPLAY.md" target="_blank" rel="noopener">查看回放步骤</a>
    </div>`;
}

async function checkPlanDigests(plan, entriesAfter) {
  const byId = new Map(entriesAfter.map((e) => [keyId(e.key), e]));
  const out = [];
  for (const item of plan.items) {
    const cur = byId.get(item.keyId);
    let digestMatch = false;
    if (cur) digestMatch = (await digestValue(cur.value)) === item.digest;
    out.push({ key: item.key, present: !!cur, digestMatch });
  }
  return out;
}

function renderFailedResult(panel, plan, txResult, verify, digestChecks) {
  panel.dataset.state = 'failed';
  const allRetained = verify.stillPresent.length === plan.items.length && digestChecks.every((c) => c.present && c.digestMatch);
  panel.innerHTML = `
    <h3><span class="big-icon">❌</span>删除事务失败 / 被中止 —— 已原子回滚，无半删结果</h3>
    <p>错误：<code>${escapeHtml(txResult.error?.name || 'AbortError')}</code> ${escapeHtml(txResult.error?.message || '')}${txResult.injected ? '（本次为故障注入触发的 abort，用于可重放验证）' : ''}</p>
    <p><strong>回滚后核验（重新读取）：</strong>${allRetained ? '全部 ' + plan.items.length + ' 个计划键仍在，且值摘要与预览完全一致 ✓' : '部分键状态异常，请查看日志'}</p>
    <ul>${digestChecks
      .map((c) => `<li>${c.present ? '保留' : '缺失'} <code>${escapeHtml(displayKey(c.key))}</code> ${c.digestMatch ? '摘要一致 ✓' : '摘要不一致 ✗'}</li>`)
      .join('')}</ul>
    <div class="actions">
      <button class="btn btn-warn btn-sm" type="button" id="btn-result-retry" data-testid="btn-result-retry">重新校验并清除（重试同一冻结计划）</button>
      <button class="btn btn-sm" type="button" data-action="regenerate">重新生成预览</button>
    </div>`;
  $('#btn-result-retry').addEventListener('click', () => runConfirmDelete(true));
}

/* ------------------------------------------------------------------ */
/* 步骤 5：升级 / 删库的阻塞等待与取消                                   */
/* ------------------------------------------------------------------ */

let waitSeq = 0;

async function startBlockingOperation(kind) {
  const target = $('#db-select').value || state.dbName || DEMO_DB_NAME;
  if (!target) {
    toast('请先选择数据库', 'warn');
    return;
  }
  if (state.activeWait && !state.activeWait.done) {
    toast('已有一个阻塞等待中的操作，请先取消或等待其完成', 'warn');
    return;
  }

  let targetVersion = null;
  if (kind === 'upgrade') {
    // 版本可能已被其它标签推进（或本页连接已关闭），发起前用短连接探测真实当前版本。
    let currentVersion = state.db && state.dbName === target ? state.db.version : null;
    if (currentVersion == null) {
      try {
        const probe = await openPlainDb(target);
        currentVersion = probe.version;
        probe.close();
      } catch {
        toast('目标库不存在或无法打开，请先初始化演示数据', 'error');
        log(`升级前探测 ${target} 版本失败：库不存在`, 'error');
        return;
      }
    }
    if (!currentVersion) {
      toast('目标库版本为 0（尚未初始化），请先初始化演示数据', 'error');
      return;
    }
    targetVersion = currentVersion + 1;
  }

  const op = { id: `wait-${++waitSeq}`, kind, db: target, targetVersion, cancelled: false, done: false, request: null };
  state.activeWait = op;
  hideBlockedPanel();
  log(`发起${kind === 'delete' ? ' deleteDatabase' : ` open(version=${targetVersion})`}：${target}（等待 blocked/成功/失败）`, 'event');

  if (kind === 'delete') {
    const request = indexedDB.deleteDatabase(target);
    op.request = request;
    request.onblocked = () => {
      log(`deleteDatabase(${target}) 收到 blocked 事件`, 'warn');
      state.registry.post({ type: 'blocked', opId: op.id, db: target, operation: 'delete' });
      if (!op.cancelled && state.activeWait === op) showBlockedPanel(op);
    };
    request.onsuccess = () => {
      op.done = true;
      clearBlockerTimer();
      log(`deleteDatabase(${target}) onsuccess：数据库已删除`, 'ok');
      state.registry.post({ type: 'db-deleted', db: target });
      closeHeldDb('删库完成');
      refreshDbList();
      if (state.activeWait === op) state.activeWait = null;
      if (op.cancelled) {
        log('注意：你此前已取消等待，但该后台删除请求最终成功——数据库确实已被删除（此为后台事件，不是取消操作的结果）', 'warn');
        toast('后台删除请求随后完成：数据库已删除（你取消的是界面等待）', 'warn', 5000);
      } else {
        hideBlockedPanel();
        toast('数据库已删除', 'ok');
      }
    };
    request.onerror = () => {
      op.done = true;
      clearBlockerTimer();
      log(`deleteDatabase(${target}) 失败：${request.error?.name} ${request.error?.message || ''}`, 'error');
      if (state.activeWait === op) state.activeWait = null;
      if (!op.cancelled) toast('删除数据库失败：' + (request.error?.message || request.error?.name), 'error');
    };
  } else {
    const request = indexedDB.open(target, targetVersion);
    op.request = request;
    request.onupgradeneeded = (event) => {
      applyUpgrade(request.result, event.oldVersion, request.transaction);
      log(`升级事务：oldVersion=${event.oldVersion} → newVersion=${event.newVersion}（已应用演示 schema 迁移）`, 'event');
    };
    request.onblocked = () => {
      log(`open(${target}, v${targetVersion}) 收到 blocked 事件`, 'warn');
      state.registry.post({ type: 'blocked', opId: op.id, db: target, operation: 'upgrade' });
      if (!op.cancelled && state.activeWait === op) showBlockedPanel(op);
    };
    request.onsuccess = () => {
      op.done = true;
      clearBlockerTimer();
      const db = request.result;
      const newVersion = db.version;
      try {
        db.close();
      } catch {
        /* ignore */
      }
      log(`升级完成：${target} 现在为 v${newVersion}（演练连接已关闭，不作为阻塞源）`, 'ok');
      state.registry.post({ type: 'upgrade-done', db: target, version: newVersion });
      refreshDbList();
      if (state.activeWait === op) state.activeWait = null;
      if (op.cancelled) {
        log('注意：你此前已取消等待，但该后台升级请求最终成功（后台事件记录，不计为取消操作的结果）', 'warn');
      } else {
        hideBlockedPanel();
        toast(`数据库已升级到 v${newVersion}；旧预览（如有）已失效`, 'ok', 4200);
        // 若当前正选着该库，重连以刷新版本与仓列表。
        if ($('#db-select').value === target) selectDb(target).catch(() => {});
      }
    };
    request.onerror = () => {
      op.done = true;
      clearBlockerTimer();
      log(`升级失败：${request.error?.name} ${request.error?.message || ''}`, 'error');
      if (state.activeWait === op) state.activeWait = null;
      if (!op.cancelled) toast('升级失败：' + (request.error?.message || request.error?.name), 'error');
    };
  }
}

function showBlockedPanel(op) {
  const panel = $('#blocked-panel');
  panel.classList.remove('hidden');
  $('#blocked-operation').textContent =
    `操作：${op.kind === 'delete' ? `删除数据库 ${op.db}` : `升级数据库 ${op.db} 到 v${op.targetVersion}`} —— blocked：等待所有打开该库的连接关闭。`;
  renderBlockerSources();
  clearBlockerTimer();
  state.blockerTimer = setInterval(() => {
    if (!$('#blocked-panel').classList.contains('hidden')) renderBlockerSources();
  }, 1000);
}

function renderBlockerSources() {
  const op = state.activeWait;
  if (!op) return;
  const blockers = findBlockerPeers(state.registry.snapshot(), op.db, state.registry.tabId);
  const rows = blockerSourceRows(blockers).map((r) => r.html);

  // 本标签自己持有的连接也可能阻塞自己发起的操作（例如演练策略设为保持阻塞）。
  if (state.db && state.dbName === op.db) {
    rows.unshift(`<div class="blocker-row" data-self="1">
      <div class="blocker-head">
        <span class="role-badge role-inspector">本检查器标签</span>
        <strong>${escapeHtml(state.registry.label)}</strong>
        <code>#${escapeHtml(shortId(state.registry.tabId))}</code>
        <span class="badge badge-warn" style="padding:1px 8px">本页持有 v${state.db.version} 连接</span>
      </div>
      <ul class="blocker-conns"><li>连接用途 inspector-preview；若策略为「保持阻塞」，它正在阻塞本次请求。</li></ul>
    </div>`);
  }

  $('#blocker-sources').innerHTML = rows.join('') +
    `<p class="muted" style="font-size:11.5px;margin:8px 2px 0">说明：IndexedDB 的 blocked 事件不直接返回阻塞者身份；以上来源由同源标签的 localStorage 心跳登记 + BroadcastChannel 推断，心跳每秒刷新。</p>`;
}

function cancelBlockingWait() {
  const op = state.activeWait;
  if (!op) {
    hideBlockedPanel();
    return;
  }
  op.cancelled = true;
  clearBlockerTimer();
  log(`用户取消等待 ${op.kind} ${op.db}：界面停止等待；不会把任何结果计为「已清除/已升级」`, 'warn');
  const panel = $('#blocked-panel');
  panel.innerHTML = `
    <h3>已取消等待</h3>
    <p class="blocked-sub">你取消的是本界面的等待状态。浏览器内的 ${op.kind === 'delete' ? 'deleteDatabase' : 'open(升级)'} 请求无法通过页面 API 中止；若阻塞连接随后关闭，它可能在后台完成，事件会继续写入下方日志。</p>
    <div class="blocked-actions">
      <button class="btn btn-sm" type="button" id="btn-close-cancelled">关闭此提示</button>
      <button class="btn btn-sm btn-ghost" type="button" id="btn-reopen-blocked">重新发起该操作</button>
    </div>`;
  $('#btn-close-cancelled').addEventListener('click', hideBlockedPanel);
  $('#btn-reopen-blocked').addEventListener('click', () => {
    hideBlockedPanel();
    startBlockingOperation(op.kind);
  });
  state.activeWait = null;
  toast('已取消等待（未声称操作完成）', 'warn');
}

function hideBlockedPanel() {
  clearBlockerTimer();
  const panel = $('#blocked-panel');
  panel.classList.add('hidden');
  // 恢复静态标题结构（cancel 时曾替换 innerHTML）。
  if (!$('#blocked-operation')) {
    panel.innerHTML = `
      <h3>⚠️ 操作被另一个标签阻塞（blocked）</h3>
      <p class="blocked-sub" id="blocked-operation">—</p>
      <div id="blocker-sources" data-testid="blocker-sources"></div>
      <div class="blocked-actions">
        <button class="btn btn-warn" id="btn-cancel-wait" data-testid="btn-cancel-wait" type="button">取消等待（不声称已清除）</button>
        <button class="btn btn-sm" id="btn-refresh-blockers" data-testid="btn-refresh-blockers" type="button">刷新阻塞来源</button>
      </div>`;
    $('#btn-cancel-wait').addEventListener('click', cancelBlockingWait);
    $('#btn-refresh-blockers').addEventListener('click', renderBlockerSources);
  }
}

function clearBlockerTimer() {
  if (state.blockerTimer) {
    clearInterval(state.blockerTimer);
    state.blockerTimer = null;
  }
}

function showDrillBanner(message, onRelease) {
  const banner = $('#drill-banner');
  banner.classList.remove('hidden');
  banner.innerHTML = `<span>${escapeHtml(message)}</span>
    <button class="btn btn-sm btn-warn" id="drill-release-btn" type="button" style="margin-left:12px">关闭本页连接并放行</button>`;
  $('#drill-release-btn').addEventListener('click', () => {
    closeHeldDb('演练手动放行');
    banner.classList.add('hidden');
    state.registry.post({ type: 'released', db: state.dbName });
    if (state.plan && state.planStatus === 'ready') {
      // 放行后对端升级/删库会继续；版本结果以 bus 事件或下次重验为准。
      log('已手动放行；若对端随后完成升级，旧预览将在升级完成事件中作废', 'warn');
    }
  });
}

/* 本页持有的预览连接收到 versionchange：默认自动关闭放行并作废计划；
   演练策略下保持阻塞并给出手动放行按钮。 */
function onHeldVersionChange(event) {
  const newVersion = event.newVersion;
  log(`本页连接收到 versionchange（newVersion=${newVersion === null ? 'null=删库' : newVersion}）`, 'warn');
  const policy = $('#block-policy').value;
  if (policy === 'hold') {
    showDrillBanner(
      `另一个标签正在${newVersion === null ? '删除数据库' : `升级到 v${newVersion}`}，而本检查器的预览连接按演练策略保持打开，正在阻塞对方。`,
      null,
    );
    return;
  }
  closeHeldDb('收到 versionchange，自动关闭放行');
  state.registry.post({ type: 'released', db: state.dbName });
  if (state.plan && state.planStatus === 'ready') {
    markPlanStale(
      `收到数据库 versionchange（请求${newVersion === null ? '删除数据库' : `升级到 v${newVersion}`}），预览时版本 v${state.plan.dbVersion} 对应的状态即将改变，旧计划作废`,
    );
  }
  refreshDbList().catch(() => {});
}

/* ------------------------------------------------------------------ */

init();
