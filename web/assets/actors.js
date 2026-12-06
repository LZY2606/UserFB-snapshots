// actors.js —— 把纯核心（document-model / menu-sync）接到帧传输上的薄装配层。
// 浏览器的 document.html / menu.html 与 Node 的 test/e2e.mjs、
// test/scenario-sim.mjs 都使用这里的 ingest 逻辑，保证“界面跑的代码”和
// “自动化跑的代码”是同一条处理链。

import { createMenuSync } from './menu-sync.js';
import { createDocumentModel } from './document-model.js';
import { handleDocumentCommand, handleMenuCommand } from './commands.js';

/**
 * 菜单侧演员：持有 MenuSync，处理中继投来的帧。
 * @param {object} opts
 * @param {(frame:object)=>void|Promise<void>} opts.post 出站帧发送
 * @param {(ev:object)=>void} [opts.onEvent] 状态机事件
 * @param {(state:object)=>void} [opts.onState] 每次状态变化后的完整状态
 * @param {(result:object)=>void} [opts.onClickResult]
 */
export function createMenuActor(opts = {}) {
  const post = opts.post ?? (() => {});
  const onState = opts.onState ?? (() => {});
  const onClickResult = opts.onClickResult ?? (() => {});

  const sync = createMenuSync({
    send: (frame) => { post(frame); },
    onEvent: (ev) => {
      // 关键事件上报给控制台（控制页剧本据此断言）。
      post({ type: 'menu-report', from: 'menu', to: 'control', ...ev });
      const state = sync.getState();
      post({ type: 'menu-report', from: 'menu', to: 'control', kind: 'state', state });
      opts.onEvent?.(ev);
      onState(state);
    },
  });

  function ingest(frame) {
    if (!frame || typeof frame !== 'object') return;
    switch (frame.type) {
      case 'snapshot': {
        // 文档切换：新文档的快照到来且当前菜单还开着旧文档的菜单，
        // 原生菜单随活动上下文切换而关闭旧会话。
        if (sync.isFrozen && frame.docId !== sync.docId) {
          const oldOpenId = sync.currentOpenId;
          const oldDocId = sync.getState().openDocId;
          sync.close();
          post({
            id: `mc_${Date.now().toString(36)}_${Math.random().toString(36).slice(2, 6)}`,
            type: 'menu-close', from: 'menu', to: 'document', ts: Date.now(),
            openId: oldOpenId, docId: oldDocId, reason: 'doc-switch',
          });
        }
        sync.applySnapshot(frame);
        break;
      }
      case 'delta':
        sync.applyDelta(frame);
        break;
      case 'availability':
        sync.applyAvailability(frame);
        break;
      case 'click-result':
        onClickResult(frame);
        break;
      case 'control-cmd':
        handleMenuCommand(sync, frame, (f) => post(f), () => onState(sync.getState()));
        break;
      default:
        // 其它帧（如 menu-open 回显）菜单侧无需处理。
        break;
    }
  }

  /** DOM 行点击的统一入口：按 data-action-id 解析并发送 click 帧。 */
  function clickRow(actionId) {
    const frame = sync.clickAction(actionId);
    if (frame) post(frame);
    return frame;
  }

  /** 真实菜单点击后的原生收尾：关闭弹窗并通知文档。 */
  async function activateRow(actionId) {
    const frame = clickRow(actionId);
    if (!frame) return null;
    const openId = sync.currentOpenId;
    const docId = sync.getState().openDocId;
    sync.close();
    await post({
      id: `mc_${Date.now().toString(36)}_${Math.random().toString(36).slice(2, 6)}`,
      type: 'menu-close', from: 'menu', to: 'document', ts: Date.now(),
      openId, docId, reason: 'item-activated',
    });
    onState(sync.getState());
    return frame;
  }

  return { sync, ingest, clickRow, activateRow };
}

/**
 * 文档侧演员：持有权威 DocumentModel，串行处理入站帧（避免命令与点击竞态）。
 * @param {object} opts
 * @param {(frame:object)=>void|Promise<void>} opts.post
 * @param {(result:object)=>void} [opts.onClickResult]
 */
export function createDocumentActor(opts = {}) {
  const post = opts.post ?? (() => {});
  const model = createDocumentModel({ emit: (frame) => { post(frame); } });
  let chain = Promise.resolve();

  function ingest(frame) {
    chain = chain.then(async () => {
      if (!frame || typeof frame !== 'object') return;
      switch (frame.type) {
        case 'click': {
          const result = model.handleClick(frame);
          await post(result);
          opts.onClickResult?.(result);
          break;
        }
        case 'menu-open':
          model.setMenuSession({ openId: frame.openId, docId: frame.docId, version: frame.version });
          break;
        case 'menu-close':
          model.clearMenuSession(frame.openId);
          break;
        case 'snapshot-request':
          model.publishSnapshot(frame.docId ?? model.getActiveDocId());
          break;
        case 'control-cmd':
          await handleDocumentCommand(model, frame);
          break;
        default:
          break;
      }
    }).catch((err) => {
      // 单个帧处理失败不能中断后续串行队列。
      console.error('[document-actor] ingest error', err);
    });
    return chain;
  }

  return { model, ingest, ready: () => chain };
}
