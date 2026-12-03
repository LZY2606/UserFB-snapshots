'use strict';

/*
 * approval.html controller.
 *
 * Wires dragula's asynchronous `approve` hook to a per-operation Promise
 * control panel: every pending drag gets a row with independent resolve
 * (accept / reject) buttons and a library-level cancel button. Also hosts
 * two deterministic scripted scenarios that mirror test/async-approval.cjs:
 *   - second operation approved first, first operation rejected later;
 *   - target container deleted while an approval is still pending.
 */
(function () {
  var dragula = window.dragula;

  var tplPanel = document.getElementById('tpl-panel');
  var composeWrap = document.getElementById('compose-wrap');
  var board = document.getElementById('compose-board');
  var queueEl = document.getElementById('pending-queue');
  var logEl = document.getElementById('event-log');
  var statPending = document.getElementById('stat-pending');
  var statApproved = document.getElementById('stat-approved');
  var statRejected = document.getElementById('stat-rejected');

  var tplBasic = document.querySelector('.tpl[data-tpl="basic"]');
  var tplChart = document.querySelector('.tpl[data-tpl="chart"]');
  var tplForm = document.querySelector('.tpl[data-tpl="form"]');

  var controllers = {};   // op.id -> { resolve, reject }
  var opRows = {};       // op.id -> <li>
  var creationOrder = []; // op ids in creation order for the script
  var closedCount = 0;
  var approvedCount = 0;
  var running = false;

  var drake = dragula([tplPanel, board], {
    // Left templates are never consumed: drag a clone.
    copy: function (el, source) {
      return source === tplPanel;
    },
    // Synchronous hit-test gate stays exactly as before.
    accepts: function (el, target) {
      return target === board;
    },
    // The application returns a Promise per drop; the demo exposes its
    // resolver/rejecter in the control queue so completion order is fully
    // under manual / script control.
    approve: function (el, target, source, sibling, op) {
      return new window.Promise(function (resolve, reject) {
        controllers[op.id] = {
          resolve: resolve,
          reject: reject,
          el: el,
          target: target,
          source: source,
          sibling: sibling
        };
      });
    }
  });

  function wait (ms) {
    return new window.Promise(function (resolve) {
      setTimeout(resolve, ms);
    });
  }

  function nowStamp () {
    var d = new Date();
    function pad (n, len) {
      var s = String(n);
      while (s.length < len) { s = '0' + s; }
      return s;
    }
    return pad(d.getHours(), 2) + ':' + pad(d.getMinutes(), 2) + ':' +
      pad(d.getSeconds(), 2) + '.' + pad(d.getMilliseconds(), 3);
  }

  function logLine (text, cls) {
    var line = document.createElement('div');
    var time = document.createElement('span');
    time.className = 'log-time';
    time.textContent = nowStamp() + '  ';
    var body = document.createElement('span');
    body.className = cls || 'log-ev';
    body.textContent = text;
    line.appendChild(time);
    line.appendChild(body);
    logEl.appendChild(line);
    logEl.scrollTop = logEl.scrollHeight;
  }

  function labelOf (el) {
    if (!el) { return 'null'; }
    var name = el.getAttribute && el.getAttribute('data-name');
    if (name) { return name; }
    if (el.id) { return '#' + el.id; }
    if (el.className) { return '.' + String(el.className).split(/\s+/)[0]; }
    return el.tagName ? el.tagName.toLowerCase() : 'node';
  }

  function updateStats () {
    statPending.textContent = String(drake.getPending().length);
    statApproved.textContent = String(approvedCount);
    statRejected.textContent = String(closedCount);
  }

  // Copies inherit the template id; drop it so placeholder clones never
  // collide with the source template's identity in the document.
  drake.on('cloned', function (clone, original, type) {
    if (type === 'copy' && clone && clone.removeAttribute) {
      clone.removeAttribute('id');
    }
  });

  drake.on('pending', function (el, target, source, sibling, op) {
    creationOrder.push(op.id);
    renderRow(op, el);
    logLine('pending  新待确认拖动 op=' + op.id + ' 占位=' + labelOf(el) +
      ' 目标=' + labelOf(target) + ' （第 ' + creationOrder.length + ' 笔）', 'log-ev');
    updateStats();
  });

  drake.on('drop', function (el, target, source, sibling) {
    logLine('drop     成功提交 ' + labelOf(el) + ' -> ' + labelOf(target) +
      '，实时 sibling=' + (sibling ? labelOf(sibling) : 'null(末尾)'), 'log-ok');
  });

  drake.on('approved', function (el, target, source, sibling, op) {
    approvedCount += 1;
    markRow(op, 'approved', 'Promise resolve(true)');
    logLine('approved op=' + op.id + ' 通过，占位原地转正', 'log-ok');
    updateStats();
  });

  drake.on('rejected', function (el, target, source, op, reason) {
    closedCount += 1;
    markRow(op, 'rejected', reason);
    logLine('rejected op=' + op.id + ' 拒绝（' + reason + '），占位已移除', 'log-bad');
    updateStats();
  });

  drake.on('pendingCancel', function (el, target, source, op, reason) {
    closedCount += 1;
    var state = reason === 'target-removed' ? 'lost'
      : reason === 'destroy' ? 'destroyed' : 'canceled';
    markRow(op, state, reason);
    var cls = reason === 'target-removed' ? 'log-warn' : 'log-bad';
    logLine('pendingCancel op=' + op.id + '（' + state + ', reason=' + reason +
      '），仅移除本笔占位', cls);
    updateStats();
  });

  function renderRow (op, el) {
    var li = document.createElement('li');
    li.className = 'op-row';
    li.id = 'row-' + op.id;

    var head = document.createElement('div');
    head.className = 'op-head';
    var name = document.createElement('span');
    name.className = 'op-name';
    name.textContent = labelOf(el);
    var id = document.createElement('span');
    id.className = 'op-id';
    id.textContent = op.id;
    var badge = document.createElement('span');
    badge.className = 'badge pending';
    badge.textContent = 'pending';
    head.appendChild(name);
    head.appendChild(id);
    head.appendChild(badge);

    var actions = document.createElement('div');
    actions.className = 'op-actions';
    var btnApprove = makeButton('通过 · resolve(true)', 'success sm', function () {
      decide(op.id, true);
    });
    var btnReject = makeButton('拒绝 · resolve(false)', 'danger sm', function () {
      decide(op.id, false);
    });
    var btnCancel = makeButton('库取消 cancelPending', 'sm', function () {
      drake.cancelPending(op.id);
    });
    actions.appendChild(btnApprove);
    actions.appendChild(btnReject);
    actions.appendChild(btnCancel);

    var reason = document.createElement('div');
    reason.className = 'op-reason';

    li.appendChild(head);
    li.appendChild(actions);
    li.appendChild(reason);
    queueEl.appendChild(li);
    opRows[op.id] = li;
  }

  function makeButton (text, cls, onClick) {
    var btn = document.createElement('button');
    btn.type = 'button';
    btn.className = 'btn ' + cls;
    btn.textContent = text;
    btn.addEventListener('click', onClick);
    return btn;
  }

  function markRow (op, state, reason) {
    var li = opRows[op.id];
    if (!li) { return; }
    var badge = li.querySelector('.badge');
    if (badge) {
      badge.className = 'badge ' + state;
      badge.textContent = state;
    }
    var reasonEl = li.querySelector('.op-reason');
    if (reasonEl) {
      reasonEl.textContent = reason ? '终态原因：' + reason : '';
    }
    var buttons = li.querySelectorAll('button');
    for (var i = 0; i < buttons.length; i++) {
      buttons[i].disabled = true;
    }
  }

  function decide (id, accepted) {
    var controller = controllers[id];
    if (!controller) { return; }
    delete controllers[id];
    controller.resolve(accepted);
  }

  // --- Container lifecycle -------------------------------------------------

  function createBoard () {
    var nb = document.createElement('div');
    nb.id = 'compose-board';
    nb.className = 'panel board';
    nb.setAttribute('data-empty', '把左侧模板拖到这里，等待审批确认…');
    composeWrap.appendChild(nb);
    if (board && drake.containers.indexOf(board) !== -1) {
      drake.containers.splice(drake.containers.indexOf(board), 1);
    }
    if (drake.containers.indexOf(nb) === -1) {
      drake.containers.push(nb);
    }
    board = nb;
    return nb;
  }

  function getBoard () {
    if (board && board.isConnected) {
      return board;
    }
    return createBoard();
  }

  function deleteBoard () {
    var old = getBoard();
    old.remove();
    var idx = drake.containers.indexOf(old);
    if (idx !== -1) { drake.containers.splice(idx, 1); }
    board = null;
    logLine('页面更新：目标容器 #compose-board 已被删除；其上待审操作由 MutationObserver  sweep 结算',
      'log-bad');
  }

  function replaceBoard () {
    var old = getBoard();
    var nb = document.createElement('div');
    nb.id = 'compose-board';
    nb.className = 'panel board';
    nb.setAttribute('data-empty', '新容器（页面更新替换），把模板拖到这里…');
    old.parentNode.insertBefore(nb, old.nextSibling);
    old.remove();
    var idx = drake.containers.indexOf(old);
    if (idx !== -1) { drake.containers.splice(idx, 1); }
    drake.containers.push(nb);
    board = nb;
    logLine('页面更新：目标容器被新节点替换；旧容器上的待审操作按 target-removed 结算，新容器已加入 drake.containers',
      'log-warn');
  }

  function softReset () {
    drake.getPending().forEach(function (op) {
      op.cancel('reset');
    });
    if (board) { board.innerHTML = ''; }
    queueEl.innerHTML = '';
    controllers = {};
    opRows = {};
    creationOrder = [];
    closedCount = 0;
    approvedCount = 0;
    updateStats();
    logLine('—— 场景已软重置（取消全部待审、清空队列与编排区）——', 'log-warn');
  }

  // --- Synthetic pointer drag (same event recipe as the Node tests) --------

  function raiseEvent (el, type, props) {
    var event = document.createEvent('Event');
    event.initEvent(type, true, true);
    Object.keys(props || {}).forEach(function (key) {
      event[key] = props[key];
    });
    el.dispatchEvent(event);
  }

  function dragOnce (sourceEl, targetEl) {
    var sRect = sourceEl.getBoundingClientRect();
    var tRect = targetEl.getBoundingClientRect();
    var sx = sRect.left + sRect.width / 2;
    var sy = sRect.top + sRect.height / 2;
    var tx = tRect.left + tRect.width / 2;
    var ty = tRect.top + tRect.height / 2;

    raiseEvent(sourceEl, 'mousedown', { which: 1, button: 0, clientX: sx, clientY: sy });
    var steps = 8;
    for (var i = 1; i <= steps; i++) {
      var x = sx + (tx - sx) * (i / steps);
      var y = sy + (ty - sy) * (i / steps);
      raiseEvent(document.documentElement, 'mousemove', {
        which: 1, button: 0, clientX: x, clientY: y
      });
    }
    raiseEvent(targetEl, 'mouseup', { which: 1, button: 0, clientX: tx, clientY: ty });
  }

  function dragTemplate (tplEl) {
    if (!tplEl) { throw new Error('template element not found'); }
    dragOnce(tplEl, getBoard());
    return creationOrder[creationOrder.length - 1];
  }

  // --- Deterministic scripted scenarios ------------------------------------

  function setRunning (value) {
    running = value;
    ['btn-script-order', 'btn-script-target', 'btn-drag-a', 'btn-drag-b'].forEach(function (id) {
      var btn = document.getElementById(id);
      if (btn) { btn.disabled = value; }
    });
  }

  function scriptOrder () {
    if (running) { return window.Promise.resolve(); }
    setRunning(true);
    softReset();
    logLine('脚本开始：创建两笔待确认拖动（A 先、B 后）', 'log-ev');
    return wait(80).then(function () {
      var id1 = dragTemplate(tplBasic);
      return wait(120).then(function () {
        var id2 = dragTemplate(tplChart);
        return wait(120).then(function () {
          logLine('脚本：第 2 笔 ' + id2 + ' 先通过', 'log-ok');
          controllers[id2].resolve(true);
          return wait(300);
        }).then(function () {
          logLine('脚本：第 1 笔 ' + id1 + ' 后拒绝', 'log-bad');
          controllers[id1].resolve(false);
          return wait(300);
        }).then(function () {
          logLine('脚本完成：B 已按当前位置提交 drop；A 被拒绝且仅移除 A 的占位', 'log-ok');
          setRunning(false);
        });
      });
    }).catch(function (err) {
      logLine('脚本出错：' + (err && err.message ? err.message : err), 'log-bad');
      setRunning(false);
    });
  }

  function scriptTargetDeleted () {
    if (running) { return window.Promise.resolve(); }
    setRunning(true);
    softReset();
    logLine('脚本开始：创建一笔待确认拖动，然后删除目标容器', 'log-ev');
    return wait(80).then(function () {
      var id = dragTemplate(tplForm);
      return wait(150).then(function () {
        logLine('脚本：Promise ' + id + ' 仍未完成，直接删除目标容器', 'log-warn');
        deleteBoard();
        return wait(400);
      }).then(function () {
        var row = opRows[id];
        var state = row ? row.querySelector('.badge').textContent : '?';
        logLine('脚本完成：op=' + id + ' 状态=' + state +
          '（MutationObserver 检测到目标消失，自动清理本笔占位；之后 resolve 也不会再发 drop）', 'log-ok');
        setRunning(false);
      });
    }).catch(function (err) {
      logLine('脚本出错：' + (err && err.message ? err.message : err), 'log-bad');
      setRunning(false);
    });
  }

  // --- Wire static buttons -------------------------------------------------

  document.getElementById('btn-drag-a').addEventListener('click', function () {
    try {
      var id = dragTemplate(tplBasic);
      logLine('手动脚本拖拽基础卡片 -> op=' + id, 'log-ev');
    } catch (err) {
      logLine('拖拽失败：' + err.message, 'log-bad');
    }
  });
  document.getElementById('btn-drag-b').addEventListener('click', function () {
    try {
      var id = dragTemplate(tplChart);
      logLine('手动脚本拖拽图表区块 -> op=' + id, 'log-ev');
    } catch (err) {
      logLine('拖拽失败：' + err.message, 'log-bad');
    }
  });
  document.getElementById('btn-delete-board').addEventListener('click', deleteBoard);
  document.getElementById('btn-replace-board').addEventListener('click', replaceBoard);
  document.getElementById('btn-soft-reset').addEventListener('click', softReset);
  document.getElementById('btn-reload').addEventListener('click', function () {
    window.location.reload();
  });
  document.getElementById('btn-script-order').addEventListener('click', scriptOrder);
  document.getElementById('btn-script-target').addEventListener('click', scriptTargetDeleted);

  // --- Synchronous-mode coexistence demo (no approve hook) -----------------

  var syncDrake = dragula([
    document.getElementById('sync-left'),
    document.getElementById('sync-right')
  ]);
  syncDrake.on('drop', function (el, target) {
    logLine('[同步模式] 即时 drop：' + labelOf(el) + ' -> ' + labelOf(target) +
      '（未经过审批，行为与上游一致）', 'log-ev');
  });

  // Exposed for the jsdom page smoke / automated verification.
  window.ApprovalDemo = {
    dragOnce: dragOnce,
    dragTemplate: dragTemplate,
    scriptOrder: scriptOrder,
    scriptTargetDeleted: scriptTargetDeleted,
    softReset: softReset,
    deleteBoard: deleteBoard,
    replaceBoard: replaceBoard,
    getState: function () {
      return {
        pending: drake.getPending().map(function (op) {
          return { id: op.id, state: op.state };
        }),
        approvedCount: approvedCount,
        closedCount: closedCount,
        boardConnected: !!(board && board.isConnected),
        queueRows: Object.keys(opRows).length
      };
    }
  };

  updateStats();
  logLine('页面就绪：从左侧拖一个模板到右侧，或点击上方确定性脚本按钮。', 'log-ok');
})();
