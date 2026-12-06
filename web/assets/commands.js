// commands.js —— 控制台剧本 / 自动化通过 control-cmd 帧驱动两个页面时，
// 文档侧与菜单侧的命令分发。document.js、menu.js 与 test/e2e.mjs、
// test/scenario-sim.mjs 复用这里的同一套真实实现，避免测试与界面行为分叉。

import { makeFrameId } from './menu-sync.js';

/**
 * 文档侧命令。cmd 是帧 payload（字段平铺）：
 * {command:'switch-doc', docId:'doc-b'} 等。
 * @returns {object|null} metrics 帧（模型内部已通过 emit 发出）
 */
export async function handleDocumentCommand(model, cmd) {
  if (!cmd || !cmd.command) return null;
  switch (cmd.command) {
    case 'reset':
      model.reset();
      break;
    case 'switch-doc':
      model.switchDoc(cmd.docId);
      break;
    case 'publish-snapshot':
      model.publishSnapshot(cmd.docId ?? model.getActiveDocId());
      break;
    case 'delete-action':
      model.deleteAction(cmd.docId, cmd.actionId);
      break;
    case 'restore-action':
      model.restoreAction(cmd.docId, cmd.actionId);
      break;
    case 'set-enabled':
      model.setEnabled(cmd.docId, cmd.actionId, cmd.enabled);
      break;
    case 'move-action':
      model.moveAction(cmd.docId, cmd.actionId, Number(cmd.dir ?? 1));
      break;
    case 'rename-action':
      model.renameAction(cmd.docId, cmd.actionId, cmd.label ?? '');
      break;
    case 'switch-radio':
      model.switchRadio(cmd.docId, cmd.group, cmd.actionId);
      break;
    case 'toggle-check':
      model.toggleCheck(cmd.docId, cmd.actionId);
      break;
    case 'add-action':
      model.addAction(cmd.docId, cmd.spec ?? { id: cmd.actionId, label: cmd.label });
      break;
    case 'edit-tick':
      model.simulateEdit(cmd.docId ?? model.getActiveDocId());
      break;
    default:
      // 未知命令忽略（前向兼容）
      break;
  }
  return model.emitMetrics();
}

/**
 * 菜单侧命令。
 * @param {object} sync createMenuSync 返回的状态机
 * @param {object} cmd control-cmd 帧
 * @param {(frame:object)=>void} send 出站帧发送器（通常 api.postFrame）
 * @param {(info?:object)=>void} [after] 渲染/刷新回调
 */
export function handleMenuCommand(sync, cmd, send, after) {
  if (!cmd || !cmd.command) return;
  switch (cmd.command) {
    case 'reset':
      sync.reset();
      after?.();
      break;
    case 'open-root': {
      // 打开某个顶层菜单标题；openId 由菜单侧生成并通过 menu-open 帧公开，
      // 剧本据此捕获真实会话 ID。
      const openId = cmd.openId ?? makeFrameId('open');
      const rows = sync.open(openId, cmd.docId ?? sync.docId);
      send({
        id: makeFrameId('mo'),
        type: 'menu-open',
        from: 'menu',
        to: 'document',
        ts: Date.now(),
        openId,
        docId: sync.openDocId ?? sync.docId,
        version: sync.frozenVersion ?? sync.appliedVersion,
        rootId: cmd.rootId ?? '',
        rowIds: rows.map((r) => r.id),
      });
      after?.();
      break;
    }
    case 'close-menu': {
      const openId = sync.currentOpenId;
      const docId = sync.getState().openDocId;
      sync.close();
      if (openId) {
        send({
          id: makeFrameId('mc'),
          type: 'menu-close',
          from: 'menu',
          to: 'document',
          ts: Date.now(),
          openId,
          docId,
        });
      }
      after?.();
      break;
    }
    default:
      break;
  }
}

/** 构造一个 control-cmd 帧（控制台/剧本用）。 */
export function controlCmd(to, command, args = {}) {
  return {
    id: makeFrameId('cc'),
    type: 'control-cmd',
    from: 'control',
    to,
    ts: Date.now(),
    command,
    ...args,
  };
}

/** 构造一个点击帧（点击注入器 / 剧本用；字段与 menu.js 真实点击完全一致）。 */
export function makeClickFrame({ docId, openId, actionId, renderVersion = 0, from = 'menu' }) {
  return {
    id: makeFrameId('clk'),
    type: 'click',
    from,
    to: 'document',
    ts: Date.now(),
    docId,
    openId,
    actionId,
    renderVersion,
  };
}
