/*
 * bridge-core.js
 *
 * 混合应用的唯一状态机实现（UMD）：
 *   - Android WebView 内作为 window.BridgeCore 运行
 *   - Node 测试内通过 require() 运行同一份代码
 *
 * 负责：草稿与版本、选择请求身份、握手实例、结果路由、
 *       待领取区（inbox）、插入回执（receipts）的去重与持久化编排。
 * 本身不碰任何 Android API；持久化通过注入的 storage 适配器完成
 * （设备上由 Java JavascriptInterface 提供文件存储，测试中为内存存储）。
 */
(function (global, factory) {
  const api = factory();
  if (typeof module !== 'undefined' && module.exports) {
    module.exports = api;
  } else {
    global.BridgeCore = api;
  }
})(typeof globalThis !== 'undefined' ? globalThis : this, function () {
  'use strict';

  const SCHEMA_VERSION = 1;

  function newId(prefix) {
    let rnd;
    if (typeof crypto !== 'undefined' && typeof crypto.randomUUID === 'function') {
      rnd = crypto.randomUUID();
    } else {
      rnd = 'id-' + Date.now().toString(36) + '-' +
        Math.random().toString(36).slice(2, 10) + '-' +
        Math.random().toString(36).slice(2, 10);
    }
    return prefix ? prefix + '_' + rnd : rnd;
  }

  /* 测试与浏览器演示用的内存存储；设备端由 Java 提供同形接口的文件存储 */
  function createMemoryStorage(initial) {
    let data = initial === undefined ? null : JSON.stringify(initial);
    return {
      load() {
        return data === null ? null : JSON.parse(data);
      },
      save(snapshot) {
        data = JSON.stringify(snapshot);
      },
      /* 测试辅助：读取但不反序列化进当前实例 */
      inspect() {
        return data === null ? null : JSON.parse(data);
      },
    };
  }

  class Draft {
    constructor(id, content) {
      this.id = id;
      this.content = content || '';
      this.version = 0;
    }

    edit(content) {
      this.content = content;
      this.version += 1;
      return this.version;
    }

    appendText(text) {
      if (this.content.length > 0 && !this.content.endsWith('\n')) {
        this.content += '\n';
      }
      this.content += text;
      if (!text.endsWith('\n')) {
        this.content += '\n';
      }
      this.version += 1;
      return this.version;
    }

    static revive(raw) {
      const d = new Draft(raw.id, raw.content);
      d.version = raw.version || 0;
      return d;
    }
  }

  class CoreState {
    constructor(storage) {
      this.storage = storage;
      this.drafts = new Map();      // draftId -> Draft
      this.requests = new Map();    // requestId -> 请求记录
      this.results = new Map();     // resultId -> 结果记录
      this.inbox = new Map();       // draftId -> [resultId] 待领取区
      this.receipts = new Map();    // draftId -> [resultId] 已确认插入回执
      this.currentDraftId = null;
      this.instance = null;         // 已握手页面实例 {instanceId, draftId}
    }

    /* 首次安装：建空草稿 */
    static create(storage, draftIds) {
      const ids = (draftIds && draftIds.length) ? draftIds.slice() : ['A', 'B'];
      const state = new CoreState(storage);
      ids.forEach((id) => {
        state.drafts.set(id, new Draft(id, ''));
        state.inbox.set(id, []);
        state.receipts.set(id, []);
      });
      state.currentDraftId = ids[0];
      state.persist();
      return state;
    }

    /* 进程重建后从持久化快照恢复 */
    static load(storage) {
      const snap = storage.load();
      if (!snap || snap.schema !== SCHEMA_VERSION) return null;
      const s = new CoreState(storage);
      (snap.drafts || []).forEach((raw) => {
        s.drafts.set(raw.id, Draft.revive(raw));
      });
      (snap.requests || []).forEach((r) => s.requests.set(r.id, r));
      (snap.results || []).forEach((r) => s.results.set(r.id, r));
      Object.keys(snap.inbox || {}).forEach((id) => {
        s.inbox.set(id, (snap.inbox[id] || []).slice());
      });
      Object.keys(snap.receipts || {}).forEach((id) => {
        s.receipts.set(id, (snap.receipts[id] || []).slice());
      });
      s.drafts.forEach((_, id) => {
        if (!s.inbox.has(id)) s.inbox.set(id, []);
        if (!s.receipts.has(id)) s.receipts.set(id, []);
      });
      s.currentDraftId = snap.currentDraftId;
      /*
       * 握手实例只存在于内存：进程被回收后旧页面实例已死，
       * 新页面完成 handshake 之前 instance 必须为 null，
       * 期间到达的结果只能进待领取区，不能绕过握手直接交付。
       */
      s.instance = null;
      return s;
    }

    static open(storage, draftIds) {
      return CoreState.load(storage) || CoreState.create(storage, draftIds);
    }

    persist() {
      const snap = {
        schema: SCHEMA_VERSION,
        currentDraftId: this.currentDraftId,
        // instance 刻意不持久化：活页面实例随进程死亡而失效
        drafts: Array.from(this.drafts.values()),
        requests: Array.from(this.requests.values()),
        results: Array.from(this.results.values()),
        inbox: {},
        receipts: {},
      };
      this.inbox.forEach((v, k) => { snap.inbox[k] = v.slice(); });
      this.receipts.forEach((v, k) => { snap.receipts[k] = v.slice(); });
      this.storage.save(snap);
      return snap;
    }

    requireDraft(draftId) {
      const d = this.drafts.get(draftId);
      if (!d) throw new Error('unknown draft: ' + draftId);
      return d;
    }

    requireRequest(requestId) {
      const r = this.requests.get(requestId);
      if (!r) throw new Error('unknown request: ' + requestId);
      return r;
    }

    hasReceipt(draftId, resultId) {
      const list = this.receipts.get(draftId) || [];
      return list.indexOf(resultId) !== -1;
    }

    /*
     * 点击选择前：先生成请求身份并记录发起草稿版本，
     * 持久化成功后才返回——宿主随后才启动系统选择器。
     */
    beginPick(draftId) {
      const draft = this.requireDraft(draftId);
      const request = {
        id: newId('req'),
        draftId: draft.id,
        draftVersion: draft.version,
        status: 'awaiting',          // awaiting | completed | cancelled | error
        resultId: null,
        error: null,
        createdAt: Date.now(),
      };
      this.requests.set(request.id, request);
      this.persist();
      return request;
    }

    /* 切换当前草稿；新页面必须重新握手后才能接收结果 */
    switchDraft(draftId) {
      this.requireDraft(draftId);
      this.currentDraftId = draftId;
      this.instance = null;
      this.persist();
      return this.currentDraftId;
    }

    /*
     * WebView 重建/重载后每个页面实例先握手。
     * 只返回同一草稿的待领取项与回执清单，绝不夹带别的草稿的数据。
     */
    handshake(instanceId, draftId) {
      this.requireDraft(draftId);
      if (!instanceId) throw new Error('instanceId required');
      this.instance = { instanceId: instanceId, draftId: draftId };
      if (this.currentDraftId !== draftId) this.currentDraftId = draftId;
      /*
       * 页面重建后，上一实例已交付但用户未确认的 ready 结果
       * 一律收进待领取区：绝不自动插入，也不会丢失。
       */
      this.results.forEach((r) => {
        if (r.draftId !== draftId || r.status !== 'ready') return;
        if (this.hasReceipt(draftId, r.id)) return;
        const box = this.inbox.get(draftId) || [];
        if (box.indexOf(r.id) === -1) {
          box.push(r.id);
          this.inbox.set(draftId, box);
        }
      });
      this.persist();
      return {
        instanceId: instanceId,
        draftId: draftId,
        inbox: (this.inbox.get(draftId) || [])
          .map((id) => this.summarizeResult(this.results.get(id)))
          .filter((r) => r && !this.hasReceipt(draftId, r.id)),
        receipts: (this.receipts.get(draftId) || []).slice(),
      };
    }

    /* 用户在确认卡片选择“暂不插入”：结果退回本草稿待领取区 */
    deferToInbox(resultId) {
      const result = this.results.get(resultId);
      if (!result) throw new Error('unknown result: ' + resultId);
      if (this.hasReceipt(result.draftId, resultId)) {
        return { alreadyApplied: true };
      }
      const box = this.inbox.get(result.draftId) || [];
      if (box.indexOf(resultId) === -1) {
        box.push(resultId);
        this.inbox.set(result.draftId, box);
        this.persist();
      }
      return { alreadyApplied: false };
    }

    summarizeResult(r) {
      if (!r) return null;
      return {
        id: r.id,
        requestId: r.requestId,
        draftId: r.draftId,
        fileName: r.fileName,
        text: r.text,
        status: r.status,
        acknowledged: r.acknowledged,
        createdAt: r.createdAt,
      };
    }

    /*
     * 选择器成功返回。路由规则：
     *  - 当前显示且已握手的页面实例属于同一草稿 -> 直接交付给页面确认
     *  - 否则（切了草稿/页面未握手/进程刚恢复）-> 进入该草稿待领取区
     *  - 已有回执的结果不会再次作为可插入项交付
     */
    routeResult(requestId, payload) {
      const request = this.requireRequest(requestId);
      if (request.status !== 'awaiting') {
        throw new Error('request not awaiting: ' + requestId + ' (' + request.status + ')');
      }
      const result = {
        id: (payload && payload.resultId) || newId('res'),
        requestId: request.id,
        draftId: request.draftId,
        fileName: (payload && payload.fileName) || 'untitled.txt',
        text: (payload && payload.text) || '',
        status: 'ready',
        acknowledged: false,
        createdAt: Date.now(),
      };
      this.results.set(result.id, result);
      request.status = 'completed';
      request.resultId = result.id;
      this.persist();

      if (this.hasReceipt(result.draftId, result.id)) {
        return { kind: 'already-applied', result: this.summarizeResult(result) };
      }
      const live = this.instance &&
        this.instance.draftId === result.draftId &&
        this.currentDraftId === result.draftId;
      if (live) {
        return { kind: 'deliver', result: this.summarizeResult(result) };
      }
      const box = this.inbox.get(result.draftId) || [];
      if (box.indexOf(result.id) === -1) box.push(result.id);
      this.inbox.set(result.draftId, box);
      this.persist();
      return { kind: 'inbox', result: this.summarizeResult(result) };
    }

    /* 用户取消：只终结请求，草稿与回执均不动 */
    routeCancel(requestId) {
      const request = this.requireRequest(requestId);
      if (request.status !== 'awaiting') {
        throw new Error('request not awaiting: ' + requestId);
      }
      request.status = 'cancelled';
      request.cancelled = true;
      this.persist();
      return request;
    }

    /* 权限失败/文件失效：明确报错，不产生结果、不产生回执、不改草稿 */
    routeError(requestId, code, message) {
      const request = this.requireRequest(requestId);
      if (request.status !== 'awaiting') {
        throw new Error('request not awaiting: ' + requestId);
      }
      request.status = 'error';
      request.error = { code: code, message: String(message) };
      this.persist();
      return request;
    }

    /* 从待领取区领取一个结果（用户在同一草稿页面主动操作） */
    claim(resultId) {
      const result = this.results.get(resultId);
      if (!result) throw new Error('unknown result: ' + resultId);
      if (this.hasReceipt(result.draftId, resultId)) {
        return { alreadyApplied: true, result: this.summarizeResult(result) };
      }
      const box = this.inbox.get(result.draftId) || [];
      const idx = box.indexOf(resultId);
      if (idx !== -1) {
        box.splice(idx, 1);
        this.inbox.set(result.draftId, box);
        this.persist();
      }
      return { alreadyApplied: false, result: this.summarizeResult(result) };
    }

    /*
     * 网页确认插入。文本追加与回执写入在同一次原子 persist 中提交，
     * 刷新或重复回调携带同一 resultId 时只返回 duplicate，绝不二次插入。
     */
    confirmInsert(resultId) {
      const result = this.results.get(resultId);
      if (!result) throw new Error('unknown result: ' + resultId);
      if (this.hasReceipt(result.draftId, resultId)) {
        return { ok: false, duplicate: true, resultId: resultId };
      }
      const draft = this.requireDraft(result.draftId);
      const version = draft.appendText(result.text);
      const list = this.receipts.get(draft.id) || [];
      list.push(result.id);
      this.receipts.set(draft.id, list);
      result.acknowledged = true;
      result.status = 'applied';
      this.persist();
      return {
        ok: true,
        duplicate: false,
        resultId: result.id,
        draftId: draft.id,
        version: version,
      };
    }

    /* 刷新/重复结果回调重放：有回执即拦截，无回执则重新路由 */
    redeliver(resultId) {
      const result = this.results.get(resultId);
      if (!result) throw new Error('unknown result: ' + resultId);
      if (this.hasReceipt(result.draftId, resultId)) {
        return { kind: 'already-applied', result: this.summarizeResult(result) };
      }
      const live = this.instance &&
        this.instance.draftId === result.draftId &&
        this.currentDraftId === result.draftId;
      if (live) {
        return { kind: 'deliver', result: this.summarizeResult(result) };
      }
      const box = this.inbox.get(result.draftId) || [];
      if (box.indexOf(resultId) === -1) box.push(resultId);
      this.inbox.set(result.draftId, box);
      this.persist();
      return { kind: 'inbox', result: this.summarizeResult(result) };
    }

    /* 显式忽略待领取项（不插入、无回执） */
    dismiss(resultId) {
      const result = this.results.get(resultId);
      if (!result) throw new Error('unknown result: ' + resultId);
      const box = this.inbox.get(result.draftId) || [];
      const idx = box.indexOf(resultId);
      if (idx !== -1) {
        box.splice(idx, 1);
        this.inbox.set(result.draftId, box);
      }
      if (result.status === 'ready') result.status = 'dismissed';
      this.persist();
      return result;
    }
  }

  return {
    SCHEMA_VERSION: SCHEMA_VERSION,
    newId: newId,
    createMemoryStorage: createMemoryStorage,
    Draft: Draft,
    CoreState: CoreState,
  };
});
