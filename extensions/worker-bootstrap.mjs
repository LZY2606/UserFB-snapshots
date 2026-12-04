// 扩展 Worker 入口（沙箱引导）。
// 宿主通过 workerData 传入扩展入口文件 URL 与初始代次；本文件只负责：
//   1. 加载本地扩展包；
//   2. 向扩展暴露三个带代次的受控资源接口（定时器 / 事件订阅 / 文档命令）；
//   3. 转发宿主的调用、状态导出、迁移指令。
// 扩展拿不到 worker 句柄，一切资源操作都经 parentPort 消息由宿主裁决，代次不符会被拒绝。
import {workerData, parentPort} from 'node:worker_threads';
import {pathToFileURL} from 'node:url';
import path from 'node:path';
import {MSG, RES} from '../server/protocol.mjs';

const entryUrl = workerData.entry.startsWith('file:')
  ? workerData.entry
  : pathToFileURL(path.resolve(workerData.entry)).href;

// 当前代次由宿主 INIT 消息刷新；扩展回调闭包看到的是“注册时”的代次，
// 这正是“旧回调迟到”场景的关键——迟到回调携带旧代次，宿主会拒绝。
let generation = workerData.generation;
let seq = 0;
const pending = new Map();
const timerCallbacks = new Map();
const eventHandlers = new Map();
const commandHandlers = new Map();
let ext = null; // 工厂完成前消息只会是资源应答；生命周期消息在 READY 之后才会到达。

function request(kind, payload) {
  const id = `${generation}-${++seq}`;
  return new Promise((resolve, reject) => {
    pending.set(id, {resolve, reject});
    parentPort.postMessage({type: MSG.RESOURCE_REQUEST, reqId: id, generation, kind, payload});
  });
}

// 三个受控资源接口，每个动作都附带扩展代次。
const resources = {
  get generation() { return generation; },

  // 定时器：set/clear 由宿主登记归属；触发时宿主把 tick 发回本 worker。
  timer: {
    set(intervalMs, callback) {
      const gen = generation;
      return request(RES.TIMER_SET, {intervalMs}).then(({timerId}) => {
        timerCallbacks.set(`${gen}:${timerId}`, {gen, fn: callback, timerId});
        return timerId;
      });
    },
    clear(timerId) {
      timerCallbacks.delete(`${generation}:${timerId}`);
      return request(RES.TIMER_CLEAR, {timerId});
    }
  },

  // 事件订阅：宿主维护 事件名 -> 代次/订阅者，emit 时按代次投递。
  events: {
    on(eventName, handler) {
      const gen = generation;
      return request(RES.EVENTS_ON, {eventName}).then(({subId}) => {
        eventHandlers.set(`${gen}:${subId}`, {gen, fn: handler, eventName, subId});
        return subId;
      });
    },
    off(subId) {
      for (const [key, h] of eventHandlers) {
        if (h.subId === subId) eventHandlers.delete(key);
      }
      return request(RES.EVENTS_OFF, {subId});
    }
  },

  // 文档命令：注册结果由宿主裁决；旧代次的迟到注册会被拒绝。
  commands: {
    register(name, handler) {
      const gen = generation;
      return request(RES.COMMAND_REGISTER, {name}).then((res) => {
        if (res && res.ok) commandHandlers.set(`${gen}:${name}`, {gen, fn: handler, name});
        return res; // {ok:true} 或 {ok:false, reason}
      });
    },
    unregister(name) {
      for (const [key, h] of commandHandlers) {
        if (h.name === name) commandHandlers.delete(key);
      }
      return request(RES.COMMAND_UNREGISTER, {name});
    }
  }
};

// 必须在扩展工厂运行前注册监听：工厂初始化期间的资源请求应答不能丢。
parentPort.on('message', async (msg) => {
  try {
    switch (msg.type) {
      case MSG.INIT:
        generation = msg.generation;
        parentPort.postMessage({type: MSG.READY, generation, version: ext.version});
        break;

      case MSG.CALL: {
        // 调用以 callId 关联；耗时调用在扩展内未决时，宿主侧计入活动调用。
        const callId = msg.callId;
        try {
          const output = await ext.transform(msg.input, callId);
          parentPort.postMessage({type: MSG.CALL_RESULT, callId, generation, ok: true, output});
        } catch (err) {
          parentPort.postMessage({
            type: MSG.CALL_RESULT, callId, generation, ok: false,
            error: String(err && err.message || err)
          });
        }
        break;
      }

      case MSG.RELEASE_BLOCK:
        // 只解开扩展内部的阻塞；transform 恢复后会自然回传真实结果，宿主按 callId 结算一次。
        if (typeof ext.release === 'function') await ext.release(msg.callId);
        break;

      case MSG.EXPORT_STATE: {
        const state = typeof ext.exportState === 'function' ? await ext.exportState() : {};
        parentPort.postMessage({type: MSG.STATE_EXPORT, generation, state});
        break;
      }

      case MSG.MIGRATE: {
        // 迁移在“新版本”worker 内执行；失败抛错即整体回滚。
        try {
          if (typeof ext.migrate !== 'function') throw new Error('新版本未实现 migrate()');
          await ext.migrate(msg.state, msg.fromVersion);
          parentPort.postMessage({type: MSG.MIGRATE_RESULT, generation, ok: true, version: ext.version});
        } catch (err) {
          parentPort.postMessage({
            type: MSG.MIGRATE_RESULT, generation, ok: false,
            error: String(err && err.message || err)
          });
        }
        break;
      }

      case MSG.RESOURCE_RESPONSE: {
        const p = pending.get(msg.reqId);
        if (!p) break;
        pending.delete(msg.reqId);
        if (msg.ok) p.resolve(msg.payload);
        else p.reject(Object.assign(new Error(msg.reason || 'resource request rejected'), {code: msg.reason}));
        break;
      }

      case MSG.TIMER_FIRED: {
        const cb = timerCallbacks.get(`${msg.generation}:${msg.timerId}`);
        if (cb) cb.fn();
        break;
      }

      case MSG.EVENT_DELIVERY: {
        for (const h of eventHandlers.values()) {
          if (h.gen === msg.generation && h.subId === msg.subId) h.fn(msg.payload);
        }
        break;
      }

      case MSG.COMMAND_INVOKE: {
        const h = commandHandlers.get(`${msg.generation}:${msg.name}`);
        if (!h) {
          parentPort.postMessage({type: MSG.COMMAND_RESULT, invokeId: msg.invokeId, ok: false, reason: 'no-handler'});
          break;
        }
        try {
          const result = await h.fn(msg.payload);
          parentPort.postMessage({type: MSG.COMMAND_RESULT, invokeId: msg.invokeId, ok: true, result});
        } catch (err) {
          parentPort.postMessage({type: MSG.COMMAND_RESULT, invokeId: msg.invokeId, ok: false, reason: String(err && err.message || err)});
        }
        break;
      }

      case MSG.SHUTDOWN:
        // 旧 worker 在成功交接后才收到；迟到消息到此为止，不再有任何注册路径。
        parentPort.removeAllListeners();
        process.exit(0);
        break;
    }
  } catch (err) {
    parentPort.postMessage({type: MSG.LOG, generation, line: 'worker error: ' + (err && err.stack || err)});
  }
});

const mod = await import(entryUrl);
if (typeof mod.default !== 'function') {
  throw new Error(`扩展 ${entryUrl} 必须 default export 一个工厂函数`);
}
// 扩展工厂返回受控的生命周期接口；options 由宿主经 workerData 传入（如演示用的迁移失败开关）。
ext = await mod.default({resources, options: workerData.options || {}});

parentPort.postMessage({type: MSG.READY, generation, version: ext.version});
