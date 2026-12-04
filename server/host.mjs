// 扩展宿主核心：Worker Threads 生命周期 + 代次守卫 + 资源台账 + 热替换状态机。
// 不依赖任何网络：浏览器表现层（server/http-app.mjs）只是本类的薄封装。
import {EventEmitter} from 'node:events';
import {Worker} from 'node:worker_threads';
import path from 'node:path';
import {fileURLToPath, pathToFileURL} from 'node:url';
import {MSG, RES} from './protocol.mjs';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const BOOTSTRAP = path.resolve(__dirname, '../extensions/worker-bootstrap.mjs');

// 本地扩展包清单（全部来自本地源码，无插件商店）。
export const LOCAL_EXTENSIONS = {
  v1: {entry: path.resolve(__dirname, '../extensions/v1/index.mjs'), label: 'v1 (n+1)'},
  v2: {entry: path.resolve(__dirname, '../extensions/v2/index.mjs'), label: 'v2 (2n+1)'},
  v3: {entry: path.resolve(__dirname, '../extensions/v3/index.mjs'), label: 'v3 (3n-1)'}
};

const READY_TIMEOUT_MS = 5000;
const REQUEST_TIMEOUT_MS = 5000;
const CALL_TIMEOUT_MS = 30000;

export class ExtensionHost extends EventEmitter {
  constructor() {
    super();
    this.generation = 0;
    this.activeSlot = null;
    this.candidate = null;
    this.phase = 'idle';        // idle | pausing | exporting | starting | migrating | handoff | rollback
    this.paused = false;
    this.logs = [];

    // 资源台账：每条资源都登记所属代次与所属槽位。
    this.timers = new Map();       // timerId -> {id, generation, intervalMs, handle, slot}
    this.eventSubs = new Map();    // subId   -> {id, generation, eventName, slot}
    this.commands = new Map();     // name    -> {name, generation, slot}（只含已发布命令）
    this.retiredTimers = [];       // 已随旧代次清除的定时器记录（用于演示迟到 tick 的守卫）

    this.activeCalls = new Map();  // callId  -> {callId, generation, startedAt, input, ...}
    this.callOwner = new Map();    // callId  -> slot
    this.slotByGen = new Map();    // generation -> slot（含启动中的槽位，供代次守卫判定）
    this.drainWaiters = new Set();
    this.upgradeCtx = null;
    this.seq = 0;
  }

  nextId(prefix) { return `${prefix}${++this.seq}`; }

  log(line) {
    const entry = {at: new Date().toISOString(), line};
    this.logs.push(entry);
    if (this.logs.length > 200) this.logs.shift();
    this.emit('state', this.snapshot());
  }

  // ---------- Worker 槽位 ----------

  async createSlot(entry, generation, options = {}) {
    const slot = {
      generation,
      entry,
      version: null,
      state: generation === this.generation ? 'active' : 'candidate',
      worker: null,
      stagedCommands: new Map(), // 候选代次暂存的命令，交接成功后才一次性发布
      delivered: {timers: 0, events: 0, commands: 0},
      commandResolvers: new Map(),
      exitPromise: null,
      resolveReady: null,
      rejectReady: null,
      onExport: null,
      onMigrate: null
    };
    const worker = new Worker(BOOTSTRAP, {
      workerData: {entry: pathToFileURL(entry).href, generation, options}
    });
    slot.worker = worker;
    // 先登记，保证扩展工厂初始化期间的资源申请能通过代次守卫。
    this.slotByGen.set(generation, slot);

    const ready = new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error(`代次 ${generation} worker 启动超时`)), READY_TIMEOUT_MS);
      slot.resolveReady = (v) => { clearTimeout(timer); resolve(v); };
      slot.rejectReady = (e) => { clearTimeout(timer); reject(e); };
    });
    slot.exitPromise = new Promise((resolve) => worker.once('exit', (code) => {
      slot.state = 'exited';
      slot.exitCode = code;
      resolve(code);
    }));

    worker.on('message', (msg) => this.dispatch(slot, msg));
    worker.on('error', (err) => {
      this.log(`worker(gen=${generation}) error: ${err.message}`);
      slot.rejectReady?.(err);
    });

    slot.version = await ready;
    return slot;
  }

  async terminateSlot(slot) {
    if (!slot || slot.state === 'exited') return;
    try { slot.worker.postMessage({type: MSG.SHUTDOWN}); } catch { /* 已退出 */ }
    await slot.worker.terminate();
    await slot.exitPromise;
  }

  async start(target = 'v1') {
    if (this.activeSlot) throw new Error('宿主已启动');
    this.generation = 1;
    this.phase = 'starting';
    const slot = await this.createSlot(LOCAL_EXTENSIONS[target].entry, this.generation);
    slot.state = 'active';
    this.activeSlot = slot;
    this.phase = 'idle';
    this.log(`已启动 ${target}，代次=${this.generation}，版本=${slot.version}`);
    this.emit('state', this.snapshot());
    return this.snapshot();
  }

  // ---------- 代次守卫 ----------

  // 只有处于 active/candidate 的槽位代次可以申请资源；
  // retired/exited 的旧代次（含迟到回调）一律拒绝。
  genAccepted(generation) {
    const slot = this.slotByGen.get(generation);
    return !!slot && (slot.state === 'active' || slot.state === 'candidate');
  }

  // 唯一裁决入口（worker 消息与界面/测试的模拟请求都走这里）。
  requestResource(generation, kind, payload) {
    if (!this.genAccepted(generation)) {
      return {ok: false, reason: 'stale-generation'};
    }
    switch (kind) {
      case RES.TIMER_SET: return {ok: true, payload: this.timerSet(generation, payload)};
      case RES.TIMER_CLEAR: return {ok: true, payload: this.timerClear(generation, payload)};
      case RES.EVENTS_ON: return {ok: true, payload: this.eventsOn(generation, payload)};
      case RES.EVENTS_OFF: return {ok: true, payload: this.eventsOff(generation, payload)};
      case RES.COMMAND_REGISTER: return {ok: true, payload: this.commandRegister(generation, payload)};
      case RES.COMMAND_UNREGISTER: return {ok: true, payload: this.commandUnregister(generation, payload)};
      default: return {ok: false, reason: 'unknown-resource'};
    }
  }

  timerSet(generation, {intervalMs}) {
    const id = this.nextId('t');
    const slot = this.slotOf(generation);
    const handle = setInterval(() => this.fireTimer(id), intervalMs);
    handle.unref?.(); // 定时器不应阻止进程退出
    this.timers.set(id, {id, generation, intervalMs, handle, slot});
    return {timerId: id};
  }

  timerClear(generation, {timerId}) {
    const entry = this.timers.get(timerId);
    if (!entry || entry.generation !== generation) return {cleared: false};
    clearInterval(entry.handle);
    this.timers.delete(timerId);
    return {cleared: true};
  }

  eventsOn(generation, {eventName}) {
    const id = this.nextId('e');
    this.eventSubs.set(id, {id, generation, eventName, slot: this.slotOf(generation)});
    return {subId: id};
  }

  eventsOff(generation, {subId}) {
    const entry = this.eventSubs.get(subId);
    if (!entry || entry.generation !== generation) return {removed: false};
    this.eventSubs.delete(subId);
    return {removed: true};
  }

  commandRegister(generation, payload = {}) {
    const name = String(payload.name || '');
    const slot = this.slotOf(generation);
    if (slot.state === 'candidate') {
      // 候选实例的命令只进暂存区，交接前对外不可见、不覆盖活动命令。
      if (slot.stagedCommands.has(name)) return {ok: false, reason: 'duplicate-command'};
      slot.stagedCommands.set(name, {name, generation, slot});
      return {ok: true};
    }
    if (this.commands.has(name)) return {ok: false, reason: 'command-exists'};
    this.commands.set(name, {name, generation, slot});
    return {ok: true};
  }

  commandUnregister(generation, {name}) {
    const slot = this.slotOf(generation);
    if (slot.state === 'candidate') {
      slot.stagedCommands.delete(name);
      return {removed: true};
    }
    const entry = this.commands.get(name);
    if (!entry || entry.generation !== generation) return {removed: false};
    this.commands.delete(name);
    return {removed: true};
  }

  slotOf(generation) {
    return this.slotByGen.get(generation) ?? null;
  }

  // 定时器到点的统一守卫：非活动代次的迟到 tick 直接丢弃，绝不投递、更不会复活资源。
  guardTimerFire(entry) {
    if (!entry || !entry.slot) return 'unknown';
    if (entry.generation !== this.generation || entry.slot.state !== 'active') return 'ignored-stale';
    entry.slot.delivered.timers++;
    entry.slot.worker.postMessage({type: MSG.TIMER_FIRED, generation: entry.generation, timerId: entry.id});
    return 'delivered';
  }

  fireTimer(timerId) { return this.guardTimerFire(this.timers.get(timerId)); }

  // 界面/测试钩子：模拟一个已退役旧定时器的迟到 tick，走同一条守卫路径。
  simulateLateTimer() {
    const retired = this.retiredTimers[this.retiredTimers.length - 1];
    if (!retired) return 'no-retired-timer';
    // 退役记录已不在 timers 台账中；构造同样的判定输入验证守卫。
    const stillRegistered = this.timers.get(retired.id);
    if (stillRegistered) return this.guardTimerFire(stillRegistered);
    return this.guardTimerFire({id: retired.id, generation: retired.generation, slot: {state: 'retired', worker: null}});
  }

  // ---------- worker 消息分发 ----------

  dispatch(slot, msg) {
    switch (msg.type) {
      case MSG.READY:
        slot.version = msg.version;
        slot.resolveReady?.(msg.version);
        break;

      case MSG.CALL_RESULT:
        this.settleCall(msg);
        break;

      case MSG.STATE_EXPORT:
        slot.onExport?.(msg.state);
        break;

      case MSG.MIGRATE_RESULT:
        slot.onMigrate?.(msg);
        break;

      case MSG.COMMAND_RESULT:
        slot.commandResolvers.get(msg.invokeId)?.(msg);
        slot.commandResolvers.delete(msg.invokeId);
        break;

      case MSG.RESOURCE_REQUEST: {
        const r = this.requestResource(msg.generation, msg.kind, msg.payload);
        slot.worker.postMessage({
          type: MSG.RESOURCE_RESPONSE,
          reqId: msg.reqId,
          ok: r.ok,
          payload: r.payload,
          reason: r.reason
        });
        break;
      }

      case MSG.LOG:
        this.log(`[gen=${msg.generation}] ${msg.line}`);
        break;
    }
  }

  // ---------- 调用管理 ----------

  // 暂停期间拒绝新调用；进行中的旧调用不受影响、继续为用户服务。
  invoke(input) {
    if (this.paused || this.phase !== 'idle' || !this.activeSlot) {
      throw Object.assign(new Error('扩展暂停接单，无法接受新调用'), {code: 'paused'});
    }
    const callId = this.nextId('c');
    const slot = this.activeSlot;
    const call = {callId, generation: slot.generation, startedAt: Date.now(), input};
    this.activeCalls.set(callId, call);
    this.callOwner.set(callId, slot);

    call.result = new Promise((resolve, reject) => {
      call.resolve = resolve;
      call.reject = reject;
      call.timeoutHandle = setTimeout(() => {
        if (this.activeCalls.has(callId)) {
          this.settleCall({callId, generation: slot.generation, ok: false, error: 'call-timeout'});
        }
      }, CALL_TIMEOUT_MS);
    });
    slot.worker.postMessage({type: MSG.CALL, callId, input});
    this.emit('state', this.snapshot());
    return {callId, result: call.result};
  }

  settleCall(msg) {
    const call = this.activeCalls.get(msg.callId);
    if (!call) return;
    clearTimeout(call.timeoutHandle);
    this.activeCalls.delete(msg.callId);
    this.callOwner.delete(msg.callId);
    if (msg.ok) {
      call.resolve({output: msg.output, generation: msg.generation, released: !!msg.released});
    } else {
      call.reject(Object.assign(new Error(msg.error || 'call failed'), {generation: msg.generation}));
    }
    this.log(`调用 ${msg.callId} 结束（gen=${msg.generation}${msg.released ? '，手动释放' : ''}）`);
    if (this.activeCalls.size === 0) {
      for (const w of this.drainWaiters) w.resolve();
      this.drainWaiters.clear();
    }
    this.emit('state', this.snapshot());
  }

  // 界面“手动释放调用”：通知持有该调用的 worker 解开阻塞，绝不终止 worker。
  async releaseCall(callId) {
    const slot = this.callOwner.get(callId);
    if (!slot) return false;
    slot.worker.postMessage({type: MSG.RELEASE_BLOCK, callId});
    return true;
  }

  waitUntilDrained(timeoutMs) {
    if (this.activeCalls.size === 0) return Promise.resolve();
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.drainWaiters.delete(waiter);
        reject(Object.assign(new Error('drain-timeout'), {code: 'drain-timeout'}));
      }, timeoutMs);
      const waiter = {
        resolve: () => { clearTimeout(timer); resolve(); },
        reject: (e) => { clearTimeout(timer); reject(e); }
      };
      this.drainWaiters.add(waiter);
    });
  }

  // ---------- 热替换状态机 ----------

  // 升级流程：暂停接单 -> 排空旧调用 -> 旧版导出 -> 候选启动 -> 候选迁移
  //          -> 成功则一次性交接；任一步失败/取消则旧版原样恢复，不留半激活实例。
  async upgrade(target, {timeoutMs = 10000, options = {}} = {}) {
    if (this.phase !== 'idle') throw new Error(`已有升级进行中（phase=${this.phase}）`);
    const spec = LOCAL_EXTENSIONS[target];
    if (!spec) throw new Error(`未知本地扩展: ${target}`);
    const oldSlot = this.activeSlot;
    const ctx = {cancelled: false, candidate: null};
    this.upgradeCtx = ctx;

    const restore = (reason) => {
      this.paused = false;
      this.phase = 'idle';
      this.candidate = null;
      this.upgradeCtx = null;
      this.log(`升级取消/失败，代次 ${oldSlot.generation}（${oldSlot.version}）恢复接单：${reason}`);
      this.emit('state', this.snapshot());
    };

    try {
      // 1) 暂停新调用
      this.paused = true;
      this.phase = 'pausing';
      this.log(`暂停接单，等待代次 ${oldSlot.generation} 的 ${this.activeCalls.size} 个活动调用完成`);
      this.emit('state', this.snapshot());

      // 2) 排空（超时或用户取消都结束等待；旧调用不被杀掉）
      try {
        await this.waitUntilDrained(timeoutMs);
      } catch {
        const reason = ctx.cancelled ? 'cancelled' : 'drain-timeout';
        restore(ctx.cancelled ? '用户取消升级' : '等待活动调用超时');
        return {ok: false, cancelled: true, reason,
                activeGeneration: oldSlot.generation, activeVersion: oldSlot.version};
      }
      if (ctx.cancelled) {
        restore('用户取消升级');
        return {ok: false, cancelled: true, reason: 'cancelled',
                activeGeneration: oldSlot.generation, activeVersion: oldSlot.version};
      }

      // 3) 旧版导出状态
      this.phase = 'exporting';
      const exportedState = await this.waitFor(oldSlot, 'onExport', REQUEST_TIMEOUT_MS,
        () => oldSlot.worker.postMessage({type: MSG.EXPORT_STATE}));
      this.log(`代次 ${oldSlot.generation} 已导出状态：${JSON.stringify(exportedState)}`);

      // 4) 启动候选新实例（此时其资源只暂存，不对外发布）
      this.phase = 'starting';
      const candidate = await this.createSlot(spec.entry, oldSlot.generation + 1, options);
      ctx.candidate = candidate;
      this.candidate = candidate;

      // 5) 候选迁移旧状态
      this.phase = 'migrating';
      const migrateMsg = await this.waitFor(candidate, 'onMigrate', REQUEST_TIMEOUT_MS, () => {
        candidate.worker.postMessage({type: MSG.MIGRATE, state: exportedState, fromVersion: oldSlot.version});
      });

      if (!migrateMsg.ok) {
        // 6a) 迁移失败：彻底销毁候选，旧版恢复，旧资源原封不动。
        this.phase = 'rollback';
        this.purgeSlotResources(candidate);
        await this.terminateSlot(candidate);
        restore(`迁移失败：${migrateMsg.error}`);
        return {ok: false, reason: 'migration-failed', detail: migrateMsg.error,
                activeGeneration: oldSlot.generation, activeVersion: oldSlot.version};
      }

      // 6b) 一次性交接（同步关键区，中间无 await，外界观察不到半激活状态）
      this.phase = 'handoff';
      this.purgeSlotResources(oldSlot);                    // 清除旧代次全部资源
      for (const entry of candidate.stagedCommands.values()) {
        this.commands.set(entry.name, {...entry, generation: candidate.generation}); // 发布新命令
      }
      candidate.stagedCommands.clear();
      oldSlot.state = 'retired';
      candidate.state = 'active';
      this.activeSlot = candidate;
      this.candidate = null;
      this.generation = candidate.generation;
      this.paused = false;
      this.phase = 'idle';
      this.upgradeCtx = null;
      const retired = oldSlot;
      await this.terminateSlot(retired); // 旧 worker 收口；迟到消息此后无路可走
      this.log(`交接完成：${retired.version}(gen=${retired.generation}) -> ${candidate.version}(gen=${candidate.generation})`);
      this.emit('state', this.snapshot());
      return {ok: true, fromGeneration: retired.generation, toGeneration: candidate.generation,
              activeVersion: candidate.version};
    } catch (err) {
      // 兜底：任何意外都回滚到旧版，绝不留下半激活候选。
      if (ctx.candidate) {
        this.purgeSlotResources(ctx.candidate);
        await this.terminateSlot(ctx.candidate).catch(() => {});
      }
      restore(`异常回滚：${err.message}`);
      return {ok: false, reason: 'exception', detail: err.message,
              activeGeneration: oldSlot.generation, activeVersion: oldSlot.version};
    }
  }

  // 取消升级：只作用于升级流程；进行中的旧调用继续运行，绝不 terminate 旧 worker。
  cancelUpgrade() {
    if (!this.upgradeCtx) return {ok: false, reason: 'no-upgrade'};
    this.upgradeCtx.cancelled = true;
    for (const w of this.drainWaiters) {
      w.reject(Object.assign(new Error('cancelled'), {code: 'cancelled'}));
    }
    this.drainWaiters.clear();
    return {ok: true};
  }

  purgeSlotResources(slot) {
    for (const [id, e] of this.timers) {
      if (e.slot === slot) {
        clearInterval(e.handle);
        this.retiredTimers.push({id: e.id, generation: e.generation});
        if (this.retiredTimers.length > 20) this.retiredTimers.shift();
        this.timers.delete(id);
      }
    }
    for (const [id, e] of this.eventSubs) {
      if (e.slot === slot) this.eventSubs.delete(id);
    }
    for (const [name, e] of this.commands) {
      if (e.slot === slot) this.commands.delete(name);
    }
    slot.stagedCommands?.clear();
  }

  waitFor(slot, key, timeoutMs, post) {
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        slot[key] = null;
        reject(new Error(`${key}-timeout`));
      }, timeoutMs);
      slot[key] = (v) => { clearTimeout(timer); slot[key] = null; resolve(v); };
      post();
    });
  }

  // ---------- 对外事件/命令（浏览器演示用） ----------

  emitDocumentEvent(eventName, payload = {}) {
    let delivered = 0;
    for (const e of this.eventSubs.values()) {
      if (e.generation !== this.generation || e.slot.state !== 'active') continue;
      e.slot.delivered.events++;
      e.slot.worker.postMessage({type: MSG.EVENT_DELIVERY, generation: e.generation, subId: e.id, eventName, payload});
      delivered++;
    }
    return delivered;
  }

  invokeCommand(name, payload = {}) {
    const entry = this.commands.get(name);
    if (!entry || entry.generation !== this.generation) {
      return Promise.resolve({ok: false, reason: 'command-not-found'});
    }
    const invokeId = this.nextId('cmd');
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        entry.slot.commandResolvers.delete(invokeId);
        reject(new Error('command-timeout'));
      }, REQUEST_TIMEOUT_MS);
      entry.slot.commandResolvers.set(invokeId, (m) => { clearTimeout(timer); resolve(m); });
      entry.slot.worker.postMessage({type: MSG.COMMAND_INVOKE, invokeId, generation: entry.generation, name, payload});
    });
  }

  // ---------- 快照（供界面渲染） ----------

  snapshot() {
    return {
      at: Date.now(),
      phase: this.phase,
      paused: this.paused,
      activeGeneration: this.generation,
      activeVersion: this.activeSlot?.version ?? null,
      candidate: this.candidate
        ? {generation: this.candidate.generation, version: this.candidate.version, state: this.candidate.state}
        : null,
      activeCalls: [...this.activeCalls.values()].map((c) => ({
        callId: c.callId, generation: c.generation, ageMs: Date.now() - c.startedAt, input: c.input
      })),
      resources: {
        timers: [...this.timers.values()].map((t) => ({id: t.id, generation: t.generation, intervalMs: t.intervalMs})),
        subscriptions: [...this.eventSubs.values()].map((e) => ({id: e.id, generation: e.generation, eventName: e.eventName})),
        commands: [...this.commands.values()].map((c) => ({name: c.name, generation: c.generation}))
      },
      retiredTimers: [...this.retiredTimers],
      slots: [this.activeSlot, this.candidate].filter(Boolean).map((s) => ({
        generation: s.generation,
        version: s.version,
        state: s.state,
        delivered: {...s.delivered},
        stagedCommands: [...(s.stagedCommands?.keys() ?? [])]
      })),
      logs: this.logs.slice(-40)
    };
  }

  async close() {
    for (const t of this.timers.values()) clearInterval(t.handle);
    for (const call of this.activeCalls.values()) {
      clearTimeout(call.timeoutHandle);
      call.reject(Object.assign(new Error('host-closed'), {code: 'host-closed'}));
    }
    this.activeCalls.clear();
    this.callOwner.clear();
    this.drainWaiters.clear();
    if (this.candidate) await this.terminateSlot(this.candidate).catch(() => {});
    if (this.activeSlot) await this.terminateSlot(this.activeSlot).catch(() => {});
    this.slotByGen.clear();
    this.timers.clear();
    this.eventSubs.clear();
    this.commands.clear();
    this.removeAllListeners();
  }
}
