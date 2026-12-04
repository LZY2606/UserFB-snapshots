/*
 * app.js —— WebView 页面控制器
 *
 * 两种宿主环境，页面逻辑完全一致，只替换适配器：
 *   1. Android 设备：window.AndroidBridge（@JavascriptInterface，文件持久化 + SAF）
 *   2. 桌面浏览器演示：localStorage + <input type=file>，由 tools/static-server.mjs 提供
 *
 * 所有路由/去重/回执规则都在 bridge-core.js 的 CoreState 内，
 * 本文件只做渲染与宿主事件转发。
 */
(function () {
  'use strict';

  const Core = window.BridgeCore;
  const DRAFT_IDS = ['A', 'B'];
  const stateKey = 'hybrid-pick-state-v1';

  /* ---------- 存储适配器 ---------- */

  const androidStorage = {
    load() {
      const raw = window.AndroidBridge.loadState();
      return raw ? JSON.parse(raw) : null;
    },
    save(snapshot) {
      window.AndroidBridge.saveState(JSON.stringify(snapshot));
    },
  };

  const browserStorage = {
    load() {
      const raw = window.localStorage.getItem(stateKey);
      return raw ? JSON.parse(raw) : null;
    },
    save(snapshot) {
      window.localStorage.setItem(stateKey, JSON.stringify(snapshot));
    },
  };

  const isDevice = typeof window.AndroidBridge !== 'undefined';
  const storage = isDevice ? androidStorage : browserStorage;

  /* ---------- 核心状态 ---------- */

  const core = Core.CoreState.open(storage, DRAFT_IDS);
  /* 每次页面加载（含 WebView 重建/重载）都是一个新实例，先握手再收结果 */
  let instanceId = Core.newId('inst');
  let handshake = core.handshake(instanceId, core.currentDraftId);
  let pendingConfirm = null;     // 当前确认卡片对应的 resultId
  let lastResultId = null;       // 供演示栏“重复回调”使用
  let suppressEditorEvent = false;

  /* ---------- DOM ---------- */

  const $ = (id) => document.getElementById(id);
  const tabs = $('draftTabs');
  const meta = $('draftMeta');
  const banner = $('banner');
  const editor = $('draftEditor');
  const pickBtn = $('pickBtn');
  const sampleButtons = $('sampleButtons');
  const confirmCard = $('confirmCard');
  const confirmInfo = $('confirmInfo');
  const confirmPreview = $('confirmPreview');
  const inboxSection = $('inboxSection');
  const inboxList = $('inboxList');
  const eventLog = $('eventLog');
  const reloadBtn = $('reloadBtn');

  function log(msg) {
    const li = document.createElement('li');
    li.textContent = new Date().toLocaleTimeString() + ' ' + msg;
    eventLog.prepend(li);
  }

  function showBanner(kind, msg) {
    banner.className = 'banner ' + kind;
    banner.textContent = msg;
  }

  function currentDraft() {
    return core.drafts.get(core.currentDraftId);
  }

  function render() {
    /* 草稿标签 */
    tabs.innerHTML = '';
    core.drafts.forEach((draft, id) => {
      const b = document.createElement('button');
      b.type = 'button';
      b.textContent = '草稿 ' + id;
      if (id === core.currentDraftId) b.className = 'active';
      b.addEventListener('click', () => switchDraft(id));
      tabs.appendChild(b);
    });

    const d = currentDraft();
    meta.textContent = '实例 ' + instanceId.slice(-8) +
      ' ｜ 草稿 ' + d.id + ' ｜ 版本 v' + d.version +
      ' ｜ 已持久化回执 ' + (core.receipts.get(d.id) || []).length + ' 条' +
      (isDevice ? '' : ' ｜ 浏览器演示模式');

    suppressEditorEvent = true;
    editor.value = d.content;
    suppressEditorEvent = false;

    renderInbox();
    if (!pendingConfirm) confirmCard.classList.add('hidden');
  }

  function renderInbox() {
    const ids = core.inbox.get(core.currentDraftId) || [];
    const visible = ids
      .map((id) => core.results.get(id))
      .filter((r) => r && !core.hasReceipt(r.draftId, r.id));
    inboxSection.classList.toggle('hidden', visible.length === 0);
    inboxList.innerHTML = '';
    visible.forEach((r) => {
      const item = document.createElement('div');
      item.className = 'inbox-item';
      const name = document.createElement('div');
      name.className = 'name';
      name.textContent = r.fileName;
      const sub = document.createElement('div');
      sub.className = 'sub';
      sub.textContent = '结果 ' + r.id.slice(-8) +
        ' ｜ 来自请求 ' + r.requestId.slice(-8) +
        ' ｜ 归属草稿 ' + r.draftId;
      const row = document.createElement('div');
      row.className = 'row';
      const claim = document.createElement('button');
      claim.type = 'button';
      claim.textContent = '领取并确认';
      claim.addEventListener('click', () => openConfirm(core.claim(r.id).result));
      const dismiss = document.createElement('button');
      dismiss.type = 'button';
      dismiss.className = 'ghost';
      dismiss.textContent = '忽略';
      dismiss.addEventListener('click', () => {
        core.dismiss(r.id);
        log('已忽略待领取结果 ' + r.id.slice(-8));
        render();
      });
      row.append(claim, dismiss);
      item.append(name, sub, row);
      inboxList.appendChild(item);
    });
  }

  /* ---------- 草稿编辑与切换 ---------- */

  editor.addEventListener('input', () => {
    if (suppressEditorEvent) return;
    currentDraft().edit(editor.value);
    core.persist();
    meta.textContent = meta.textContent.replace(/版本 v\d+/, '版本 v' + currentDraft().version);
  });

  function switchDraft(targetId) {
    if (targetId === core.currentDraftId) return;
    flushEditor();
    core.switchDraft(targetId);
    /* 切换草稿视为更换页面实例：新实例重新握手，旧实例不再收结果 */
    instanceId = Core.newId('inst');
    handshake = core.handshake(instanceId, targetId);
    pendingConfirm = null;
    log('切换到草稿 ' + targetId + '，新实例 ' + instanceId.slice(-8) + ' 完成握手');
    render();
  }

  function flushEditor() {
    const d = currentDraft();
    if (editor.value !== d.content) {
      d.edit(editor.value);
      core.persist();
    }
  }

  reloadBtn.addEventListener('click', () => {
    flushEditor();
    location.reload();
  });

  /* ---------- 选择文件 ---------- */

  pickBtn.addEventListener('click', () => {
    flushEditor();
    /* 关键顺序：请求身份与发起草稿版本先落盘，再请宿主启动选择器 */
    const request = core.beginPick(core.currentDraftId);
    log('已持久化请求 ' + request.id.slice(-8) +
      '（草稿 ' + request.draftId + ' @v' + request.draftVersion + '），启动选择器');
    showBanner('info', '正在等待系统文档选择器返回……（请求 ' + request.id.slice(-8) + '）');
    if (isDevice) {
      window.AndroidBridge.pickFile(request.id);
    } else {
      browserPick(request.id);
    }
  });

  /* ---------- 宿主事件：结果 / 取消 / 错误 ---------- */

  function handleResultEvent(event) {
    const request = core.requests.get(event.requestId);
    if (!request) {
      showBanner('error', '收到无法识别的选择结果：请求 ' + String(event.requestId) + ' 不存在，已丢弃');
      log('丢弃未知请求结果 ' + event.requestId);
      return;
    }
    let routed;
    try {
      routed = core.routeResult(event.requestId, {
        fileName: event.fileName,
        text: event.text,
      });
    } catch (e) {
      showBanner('error', '结果处理失败：' + e.message);
      log('routeResult 抛错：' + e.message);
      return;
    }
    lastResultId = routed.result.id;
    if (routed.kind === 'already-applied') {
      showBanner('info', '重复结果回调：该文件已插入过（回执已持久化），本次不再插入');
      log('拦截重复结果 ' + routed.result.id.slice(-8));
      render();
      return;
    }
    if (routed.kind === 'inbox') {
      showBanner('info', '选择完成，但当前页面属于草稿 ' + core.currentDraftId +
        '，结果归属草稿 ' + routed.result.draftId +
        '，已放入该草稿待领取区，不会插入当前文档');
      log('结果 ' + routed.result.id.slice(-8) + ' 进入草稿 ' +
        routed.result.draftId + ' 待领取区');
      render();
      return;
    }
    /* deliver：仅当握手实例与结果草稿一致 */
    log('结果 ' + routed.result.id.slice(-8) + ' 交付给当前实例，等待网页确认');
    openConfirm(routed.result);
    render();
  }

  function openConfirm(result) {
    if (!result) return;
    if (core.hasReceipt(result.draftId, result.id)) {
      showBanner('info', '该结果已有插入回执，不能再次插入');
      return;
    }
    pendingConfirm = result.id;
    confirmInfo.textContent = '文件「' + result.fileName + '」将插入草稿 ' +
      result.draftId + '（结果 ' + result.id.slice(-8) + '）';
    confirmPreview.textContent = result.text;
    confirmCard.classList.remove('hidden');
    confirmCard.scrollIntoView({ behavior: 'smooth' });
  }

  $('confirmYes').addEventListener('click', () => {
    if (!pendingConfirm) return;
    const outcome = core.confirmInsert(pendingConfirm);
    if (outcome.duplicate) {
      showBanner('info', '检测到重复确认：回执已存在，草稿只插入一次');
      log('confirmInsert 拦截重复 resultId ' + pendingConfirm.slice(-8));
    } else {
      showBanner('success', '已插入草稿 ' + outcome.draftId +
        '，回执已持久化（新版本 v' + outcome.version + '）');
      log('确认插入 ' + pendingConfirm.slice(-8) + ' -> 草稿 ' +
        outcome.draftId + ' v' + outcome.version);
    }
    pendingConfirm = null;
    render();
  });

  $('confirmNo').addEventListener('click', () => {
    if (!pendingConfirm) return;
    core.deferToInbox(pendingConfirm);
    showBanner('info', '未插入：结果已退回待领取区，草稿内容未改动');
    log('用户暂不插入，' + pendingConfirm.slice(-8) + ' 退回待领取区');
    pendingConfirm = null;
    render();
  });

  function handleCancelEvent(event) {
    const before = currentDraft().content;
    try {
      core.routeCancel(event.requestId);
    } catch (e) {
      showBanner('error', '取消事件无法登记：' + e.message);
      log('routeCancel 抛错：' + e.message);
      return;
    }
    const after = currentDraft().content;
    const untouched = before === after;
    showBanner('info', '用户取消了文件选择，草稿保持不变' + (untouched ? '' : '（异常：内容发生变化）'));
    log('请求 ' + event.requestId.slice(-8) + ' 取消，草稿未清空=' + untouched);
    render();
  }

  function handleErrorEvent(event) {
    try {
      core.routeError(event.requestId, event.code, event.message);
    } catch (e) {
      showBanner('error', '错误事件无法登记：' + e.message);
      log('routeError 抛错：' + e.message);
      return;
    }
    showBanner('error', '文件读取失败（' + event.code + '）：' + event.message +
      '。未产生插入，也没有插入完成状态。');
    log('请求 ' + event.requestId.slice(-8) + ' 报错 ' + event.code + '：' + event.message);
    render();
  }

  /* Java 宿主通过 evaluateJavascript 调用；浏览器演示适配器同样调用此入口 */
  window.__app = {
    onHostEvent(event) {
      if (!event || !event.type) return;
      if (event.type === 'result') handleResultEvent(event);
      else if (event.type === 'cancel') handleCancelEvent(event);
      else if (event.type === 'error') handleErrorEvent(event);
      else log('未知宿主事件：' + event.type);
    },
  };

  /* ---------- 随包本地样例 ---------- */

  async function bootSamples() {
    let samples = [];
    if (isDevice) {
      samples = JSON.parse(window.AndroidBridge.listSamples());
    } else {
      const resp = await fetch('samples/index.json');
      samples = await resp.json();
    }
    samples.forEach((s) => {
      const b = document.createElement('button');
      b.type = 'button';
      b.textContent = s.name;
      b.addEventListener('click', () => insertSample(s));
      sampleButtons.appendChild(b);
    });
  }

  async function insertSample(sample) {
    flushEditor();
    const request = core.beginPick(core.currentDraftId);
    let text;
    if (isDevice) {
      text = window.AndroidBridge.loadSample(sample.path);
    } else {
      const resp = await fetch('samples/' + sample.path);
      text = await resp.text();
    }
    log('样例 ' + sample.name + ' 走与 SAF 完全相同的结果路由（请求 ' +
      request.id.slice(-8) + '）');
    handleResultEvent({
      type: 'result',
      requestId: request.id,
      fileName: sample.name,
      text: text,
    });
  }

  /* ---------- 浏览器演示适配器 ---------- */

  function browserPick(requestId) {
    const input = document.createElement('input');
    input.type = 'file';
    input.accept = 'text/*,.txt,.md,.json,.csv,text/plain';
    input.style.display = 'none';
    input.addEventListener('change', () => {
      const file = input.files && input.files[0];
      if (!file) {
        handleCancelEvent({ type: 'cancel', requestId: requestId });
        return;
      }
      const reader = new FileReader();
      reader.onload = () => {
        handleResultEvent({
          type: 'result',
          requestId: requestId,
          fileName: file.name,
          text: String(reader.result || ''),
        });
      };
      reader.onerror = () => {
        handleErrorEvent({
          type: 'error',
          requestId: requestId,
          code: 'BROWSER_READ_FAILED',
          message: String(reader.error && reader.error.message || 'FileReader 失败'),
        });
      };
      reader.readAsText(file);
    }, { once: true });
    document.body.appendChild(input);
    input.click();
    setTimeout(() => input.remove(), 60000);
  }

  /* 演示栏：仅浏览器模式显示，用来制造重复回调与宿主错误 */
  if (!isDevice) {
    const bar = document.createElement('section');
    bar.className = 'card';
    bar.innerHTML = '<h3>浏览器演示工具（设备上由系统选择器/进程回收产生同类事件）</h3>';
    const mk = (label, fn) => {
      const b = document.createElement('button');
      b.type = 'button';
      b.className = 'ghost';
      b.style.marginRight = '8px';
      b.textContent = label;
      b.addEventListener('click', fn);
      bar.appendChild(b);
    };
    mk('模拟重复结果回调', () => {
      if (!lastResultId) return showBanner('info', '还没有可重放的结果');
      const r = core.redeliver(lastResultId);
      log('演示重放结果 ' + lastResultId.slice(-8) + ' -> ' + r.kind);
      if (r.kind === 'already-applied') {
        showBanner('info', '重复回调被回执拦截，草稿只插入一次');
      } else if (r.kind === 'inbox') {
        showBanner('info', '重放时实例/草稿不匹配，结果进入待领取区');
      } else {
        openConfirm(r.result);
      }
      render();
    });
    mk('模拟宿主读取错误', () => {
      const request = core.beginPick(core.currentDraftId);
      handleErrorEvent({
        type: 'error',
        requestId: request.id,
        code: 'PERMISSION_DENIED',
        message: '无法取得读取权限（演示）',
      });
    });
    document.body.appendChild(bar);
  }

  /* ---------- 启动 ---------- */

  log('页面实例 ' + instanceId.slice(-8) + ' 握手完成，当前草稿 ' +
    handshake.draftId + '，待领取 ' + handshake.inbox.length +
    ' 条，回执 ' + handshake.receipts.length + ' 条');
  if (handshake.inbox.length > 0) {
    showBanner('info', '恢复出 ' + handshake.inbox.length +
      ' 条属于本草稿但未确认的结果，已放入待领取区');
  }
  bootSamples().catch((e) => log('样例加载失败：' + e.message));
  render();
})();
