/*
 * Drawflow 协同适配层 —— 两实例示例页面逻辑
 * ------------------------------------------------------------------
 * 依赖（由 HTML 以普通 <script> 引入，无需构建 / 网络服务）：
 *   ../dist/drawflow.min.js        提供全局 Drawflow 类
 *   ../dist/drawflow-collab.js     提供全局 DrawflowCollab 命名空间
 *     { DrawflowCollab, CollabSession, OP_TYPE, COLLAB_CODE, uid, edgeKeyOf }
 *
 * 传输模型（本示例刻意做成“页面内手动释放队列”）：
 *   编辑器 A/B 各挂一个 DrawflowCollab；
 *   collab.onLocalOperation(op => queues[方向].push(item))；
 *   点击“释放”时才把队列项交给对端 collab.applyRemote(op)，
 *   并把结果（applied / duplicate / staged）渲染出来。
 * 真实应用只需把 queue.push / release 换成 WebSocket / BroadcastChannel。
 */
(function () {
  'use strict';

  const Drawflow = window.Drawflow;
  const CF = window.DrawflowCollab;
  if (!Drawflow || !CF || !CF.DrawflowCollab) {
    document.body.insertAdjacentHTML(
      'afterbegin',
      '<div style="padding:16px;color:#a02626;font-family:sans-serif">资源未加载：请先运行 <code>node scripts/build-collab.cjs</code> 生成 dist/drawflow-collab.js，并确认 dist/drawflow.min.js 存在。</div>'
    );
    return;
  }
  const { DrawflowCollab, OP_TYPE, COLLAB_CODE, uid } = CF;

  const $ = (sel, root = document) => root.querySelector(sel);
  const $$ = (sel, root = document) => Array.from(root.querySelectorAll(sel));

  /* ---------------- 两个编辑器实例 ---------------- */

  const editors = {
    a: createEditor('a', 'drawflow-a', 'actor-a'),
    b: createEditor('b', 'drawflow-b', 'actor-b'),
  };

  function createEditor(side, containerId, actorId) {
    const container = document.getElementById(containerId);
    const df = new Drawflow(container);
    df.start();
    const collab = new DrawflowCollab(df, { actorId, roomId: 'two-editor-demo' });
    const ed = {
      side, actorId, container, df, collab,
      nodeSeq: 0,
      lastNodeId: null,
    };
    // 远端应用 / 暂存时刷新统计与日志
    collab.on('applied', ({ op, origin }) => {
      if (origin === 'remote') {
        log(side, 'remote', `应用 ${op.type} · ${op.opId}（${op.actorId}#${op.actorSeq}）`);
      }
      refreshStats();
      renderQueues();
    });
    collab.on('staged', ({ op, missing }) => {
      log(side, 'sys', `暂存 ${op.opId}（${op.type}），等待依赖/实体：${(missing || []).join(', ')}`);
      refreshStats();
    });
    return ed;
  }

  /* ---------------- 手动释放队列（传输层替身） ---------------- */

  /** 方向键：from -> to */
  const DIRECTIONS = {
    'a→b': { from: 'a', to: 'b', pendingEl: 'queue-pending-ab', releasedEl: 'queue-released-ab', countEl: 'qcount-ab' },
    'b→a': { from: 'b', to: 'a', pendingEl: 'queue-pending-ba', releasedEl: 'queue-released-ba', countEl: 'qcount-ba' },
  };
  const queues = { 'a→b': [], 'b→a': [] };
  const released = { 'a→b': [], 'b→a': [] };

  // 本地操作 -> 对应方向队列
  editors.a.collab.onLocalOperation((op) => enqueue('a→b', op, 'local'));
  editors.b.collab.onLocalOperation((op) => enqueue('b→a', op, 'local'));

  function enqueue(dir, op, source) {
    queues[dir].push({ op, source: source || 'scripted', state: 'pending' });
    log(DIRECTIONS[dir].from, 'local', `本地产生 ${op.type} · ${op.opId} 进入队列 ${dir}`);
    renderQueues();
    refreshStats();
  }

  function releaseOne(dir) {
    const item = queues[dir].shift();
    if (!item) return null;
    const target = editors[DIRECTIONS[dir].to].collab;
    const res = target.applyRemote(item.op);
    item.state = res.status;
    item.result = res;
    released[dir].unshift(item);
    if (released[dir].length > 50) released[dir].pop();
    const tag = { applied: '已应用', duplicate: '重复忽略', staged: '已暂存', invalid: '非法' }[res.status] || res.status;
    log(DIRECTIONS[dir].to, res.status === 'duplicate' ? 'sys' : 'remote',
      `释放 ${dir}：${item.op.opId} -> ${tag}${res.missing ? '（缺 ' + res.missing.join(',') + '）' : ''}`);
    if (res.status === 'applied' && res.drained && res.drained.length) {
      for (const d of res.drained) {
        log(DIRECTIONS[dir].to, 'remote', `链式释放暂存操作 ${d.op.opId}（${d.op.type}）`);
      }
    }
    renderQueues();
    refreshStats();
    return { item, res };
  }

  function releaseAll(dir) {
    let n = 0;
    while (queues[dir].length) {
      releaseOne(dir);
      n++;
    }
    return n;
  }

  function resend(dir, item) {
    const target = editors[DIRECTIONS[dir].to].collab;
    const res = target.applyRemote(item.op);
    log(DIRECTIONS[dir].to, 'sys', `重发 ${item.op.opId} -> ${res.status}（验证重复安全）`);
    renderQueues();
    refreshStats();
  }

  /* ---------------- 队列渲染 ---------------- */

  function esc(s) {
    return String(s == null ? '' : s).replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
  }

  function opSummary(op) {
    const bits = [op.type];
    if (op.node?.id || op.nodeId) bits.push('node=' + (op.node?.id || op.nodeId));
    if (op.portId) bits.push('port=' + op.portId);
    if (op.outPort || op.inPort) bits.push(`${op.outPort || '?'}→${op.inPort || '?'}`);
    return bits.join(' · ');
  }

  function renderQueues() {
    for (const [dir, cfg] of Object.entries(DIRECTIONS)) {
      const pendingUl = document.getElementById(cfg.pendingEl);
      const releasedUl = document.getElementById(cfg.releasedEl);
      document.getElementById(cfg.countEl).textContent = `待释放 ${queues[dir].length} / 已投递 ${released[dir].length}`;

      pendingUl.innerHTML = queues[dir].length
        ? queues[dir].map((item, i) => `
          <li>
            <span class="tag t-pending">待释放</span>
            <span class="op-id">${esc(item.op.opId)}</span><br />
            <span class="op-meta">${esc(opSummary(item.op))}｜${esc(item.op.actorId)}#${item.op.actorSeq}｜deps:${(item.op.deps || []).length}${item.source === 'scripted' ? '｜脚本序列' : ''}</span>
          </li>`).join('')
        : '<li class="empty-tip">队列空：在对应编辑器里添加节点 / 拖动 / 连线 / 撤销，或注入演示序列。</li>';

      releasedUl.innerHTML = released[dir].length
        ? released[dir].map((item) => `
          <li>
            <span class="tag t-${item.state}">${({ applied: '已应用', duplicate: '重复', staged: '暂存', invalid: '非法' })[item.state] || item.state}</span>
            <span class="op-id">${esc(item.op.opId)}</span><br />
            <span class="op-meta">${esc(opSummary(item.op))}</span><br />
            <button class="resend" data-dir="${dir}" data-opid="${esc(item.op.opId)}">重发此消息</button>
          </li>`).join('')
        : '<li class="empty-tip">尚未投递。</li>';
    }
  }

  // 重发按钮（事件委托）
  document.addEventListener('click', (e) => {
    const btn = e.target.closest?.('.resend');
    if (!btn) return;
    const dir = btn.dataset.dir;
    const opId = btn.dataset.opid;
    const item = released[dir].find((it) => it.op.opId === opId);
    if (item) resend(dir, item);
  });

  /* ---------------- 统计 / 日志 / 横幅 ---------------- */

  function refreshStats() {
    for (const side of ['a', 'b']) {
      const ed = editors[side];
      let counts;
      try {
        counts = ed.collab.inspect().counts;
      } catch (err) {
        counts = null;
      }
      const el = document.getElementById('stats-' + side);
      if (!counts) { el.innerHTML = '<span class="chip">统计不可用</span>'; continue; }
      el.innerHTML = `
        <span class="chip">节点 <b>${counts.nodes}</b>（DOM ${counts.domNodes}）</span>
        <span class="chip">端口 <b>${counts.ports}</b>（DOM ${counts.domPorts}）</span>
        <span class="chip">连线 <b>${counts.connections}</b>（SVG ${counts.domConnections}）</span>
        <span class="chip">已处理 op <b>${counts.processedOps}</b></span>
        <span class="chip ${counts.stagedOps ? 'staged' : ''}">暂存 <b>${counts.stagedOps}</b></span>`;
    }
  }

  const logEl = document.getElementById('log');
  function log(side, kind, message) {
    const time = new Date().toLocaleTimeString('zh-CN', { hour12: false }) +
      '.' + String(new Date().getMilliseconds()).padStart(3, '0');
    const line = document.createElement('div');
    line.className = `log-line log-${kind}`;
    line.innerHTML = `<span class="t-time">[${time}]</span> <span class="t-${kind}">${esc(side.toUpperCase())}</span> ${esc(message)}`;
    logEl.appendChild(line);
    while (logEl.childNodes.length > 260) logEl.removeChild(logEl.firstChild);
    logEl.scrollTop = logEl.scrollHeight;
  }

  function banner(side, message, isError) {
    const el = document.getElementById('banner-' + side);
    el.hidden = false;
    el.className = 'banner ' + (isError ? 'error' : 'info');
    el.textContent = message;
    clearTimeout(el._timer);
    el._timer = setTimeout(() => { el.hidden = true; }, 6000);
  }

  /* ---------------- 编辑器工具动作 ---------------- */

  function currentTargetNode(ed) {
    const sel = ed.df.node_selected;
    if (sel && sel.id && sel.id.startsWith('node-')) return sel.id.slice(5);
    return ed.lastNodeId;
  }

  function addNode(side) {
    const ed = editors[side];
    ed.nodeSeq += 1;
    const n = ed.nodeSeq;
    const nodeId = uid('node');
    const inId = uid('pin');
    const outId = uid('pout');
    const res = ed.collab.addNode({
      id: nodeId,
      name: `节点 ${n}`,
      html: `<div class="cf-node"><strong>节点 ${n}</strong><div class="cf-node-sub">${side.toUpperCase()} · ${nodeId.slice(-8)}</div></div>`,
      pos_x: 36 + ((n - 1) % 3) * 170 + (side === 'b' ? 12 : 0),
      pos_y: 40 + ((n - 1) % 4) * 86,
      inputs: [{ id: inId }],
      outputs: [{ id: outId }],
    });
    ed.lastNodeId = nodeId;
    log(side, 'local', `添加节点 ${nodeId}（含端口 ${inId}/${outId}）`);
    refreshStats();
    return res;
  }

  function addPort(side, kind) {
    const ed = editors[side];
    const nodeId = currentTargetNode(ed);
    if (!nodeId) {
      banner(side, '请先点击选中一个节点，或先“添加节点”。', true);
      return;
    }
    const res = ed.collab.addPort(nodeId, kind);
    log(side, 'local', `节点 ${nodeId} 新增${kind === 'out' ? '输出' : '输入'}端口 ${res.op.portId}`);
    refreshStats();
  }

  function deleteSelectedNode(side) {
    const ed = editors[side];
    const nodeId = currentTargetNode(ed);
    if (!nodeId) {
      banner(side, '请先点击选中要删除的节点。', true);
      return;
    }
    ed.collab.removeNode(nodeId);
    ed.lastNodeId = null;
    log(side, 'local', `删除节点 ${nodeId}（级联其端口与连线）`);
    refreshStats();
  }

  function deleteSelectedConnection(side) {
    const ed = editors[side];
    const path = ed.df.connection_selected;
    const svg = path && path.parentElement;
    if (!svg || !svg.classList || svg.classList[0] !== 'connection') {
      banner(side, '请先点击选中一条连线（连线变高亮）再删除。', true);
      return;
    }
    const cls = svg.classList;
    const d = {
      inNode: cls[1].replace('node_in_node-', ''),
      outNode: cls[2].replace('node_out_node-', ''),
      outPort: cls[3],
      inPort: cls[4],
    };
    ed.collab.removeConnection(d);
    log(side, 'local', `删除连线 ${d.outPort}→${d.inPort}`);
    refreshStats();
  }

  function undo(side) {
    const ed = editors[side];
    const r = ed.collab.undoLocal();
    if (r.ok) {
      log(side, 'undo', `撤销本地操作 ${r.undoneOpId}（${r.inverseOp.type}），补偿 op ${r.inverseOp.opId} 已入队`);
      banner(side, `已撤销 ${r.undoneOpId}，反向操作 ${r.inverseOp.opId} 已进入 ${side === 'a' ? 'A→B' : 'B→A'} 队列，释放后对端同步。`, false);
    } else {
      log(side, 'block', `撤销被拒绝 [${r.code}] ${r.reason || ''}`);
      banner(side, `撤销被公开冲突规则拒绝（${r.code}）：${r.reason || ''}`, true);
    }
    refreshStats();
    renderQueues();
  }

  // 面板工具栏事件委托
  document.addEventListener('click', (e) => {
    const btn = e.target.closest?.('.toolbar .btn[data-action]');
    if (!btn) return;
    const panel = btn.closest('.editor-panel');
    const side = panel?.dataset.side;
    if (!side) return;
    switch (btn.dataset.action) {
      case 'add-node': addNode(side); break;
      case 'add-in': addPort(side, 'in'); break;
      case 'add-out': addPort(side, 'out'); break;
      case 'del-node': deleteSelectedNode(side); break;
      case 'del-conn': deleteSelectedConnection(side); break;
      case 'undo': undo(side); break;
    }
  });

  // 顶部队列控制
  $('#btn-release-ab-one').addEventListener('click', () => releaseOne('a→b'));
  $('#btn-release-ba-one').addEventListener('click', () => releaseOne('b→a'));
  $('#btn-release-ab-all').addEventListener('click', () => { log('sys', 'sys', `手动释放 A→B 全部 ${releaseAll('a→b')} 条`); });
  $('#btn-release-ba-all').addEventListener('click', () => { log('sys', 'sys', `手动释放 B→A 全部 ${releaseAll('b→a')} 条`); });
  $('#btn-clear-log').addEventListener('click', () => { logEl.innerHTML = ''; });

  /* ---------------- 固定演示序列注入（与 test/collab.verify.cjs 同构） ---------------- */

  function demoOp(opId, actorId, actorSeq, type, payload, deps) {
    return { opId, actorId, actorSeq, deps: deps || [], type, ...payload };
  }

  function injectOoo() {
    // S2：固定乱序 [conn, pOut, pIn, nDst, nSrc] 进入 A→B，接收方为 B
    const ops = [
      demoOp('demo-oo-c1', 'demo-b', 1, OP_TYPE.CONN_ADD,
        { outNode: 'N_OO_S', outPort: 'POUT_OO', inNode: 'N_OO_D', inPort: 'PIN_OO' },
        ['demo-oo-p-out', 'demo-oo-p-in']),
      demoOp('demo-oo-p-out', 'demo-a', 3, OP_TYPE.PORT_ADD,
        { nodeId: 'N_OO_S', kind: 'out', portId: 'POUT_OO' }, ['demo-oo-n-src']),
      demoOp('demo-oo-p-in', 'demo-a', 4, OP_TYPE.PORT_ADD,
        { nodeId: 'N_OO_D', kind: 'in', portId: 'PIN_OO' }, ['demo-oo-n-dst']),
      demoOp('demo-oo-n-dst', 'demo-a', 2, OP_TYPE.NODE_ADD,
        { node: { id: 'N_OO_D', name: '乱序目的', html: '<div class="cf-node"><strong>乱序 D</strong></div>', pos_x: 300, pos_y: 120 } }),
      demoOp('demo-oo-n-src', 'demo-a', 1, OP_TYPE.NODE_ADD,
        { node: { id: 'N_OO_S', name: '乱序源', html: '<div class="cf-node"><strong>乱序 S</strong></div>', pos_x: 40, pos_y: 120, outputs: [{ id: 'POUT_OO' }] } }),
    ];
    ops.forEach((op) => queues['a→b'].push({ op, source: 'scripted', state: 'pending' }));
    log('sys', 'sys', '已注入演示①乱序序列 5 条到 A→B（故意乱序）。请逐条点“释放 A→B 下一条”，观察暂存与链式释放。');
    renderQueues();
    refreshStats();
  }

  function injectCf(edgeFirst, dir) {
    // S3：并发删端口 + 加连线。edgeFirst=true：先加边后删端口（级联删除）；
    // edgeFirst=false：先删端口后加边（连线被 endpoint-deleted 拒绝）。
    const p = edgeFirst ? 'demo-cf1' : 'demo-cf2';
    const dirLabel = dir;
    const ops = [
      demoOp(`${p}-n1`, 'demo-a', 1, OP_TYPE.NODE_ADD, {
        node: { id: 'N_CF1', name: '冲突源', html: '<div class="cf-node"><strong>CF1</strong></div>', pos_x: 40, pos_y: 300, outputs: [{ id: 'PO_CF1' }] },
      }),
      demoOp(`${p}-n2`, 'demo-a', 2, OP_TYPE.NODE_ADD, {
        node: { id: 'N_CF2', name: '冲突目标', html: '<div class="cf-node"><strong>CF2</strong></div>', pos_x: 300, pos_y: 300, inputs: [{ id: 'PI_CF2' }] },
      }),
    ];
    const del = demoOp(`${p}-del`, 'demo-a', 10, OP_TYPE.PORT_REMOVE,
      { nodeId: 'N_CF2', portId: 'PI_CF2' }, [`${p}-n2`]);
    const edge = demoOp(`${p}-edge`, 'demo-b', 11, OP_TYPE.CONN_ADD,
      { outNode: 'N_CF1', outPort: 'PO_CF1', inNode: 'N_CF2', inPort: 'PI_CF2' },
      [`${p}-n1`, `${p}-n2`]);
    if (edgeFirst) ops.push(edge, del); else ops.push(del, edge);
    ops.forEach((op) => queues[dirLabel].push({ op, source: 'scripted', state: 'pending' }));
    log('sys', 'sys', `已注入演示${edgeFirst ? '②' : '③'}（${edgeFirst ? '边先到达，随后删端口级联删边' : '删端口先到达，加边应被拒绝'}）到 ${dirLabel}，共 ${ops.length} 条。请逐条释放并核对画布无幽灵边。`);
    renderQueues();
    refreshStats();
  }

  $('#btn-inject-ooo').addEventListener('click', injectOoo);
  $('#btn-inject-cf-edgefirst').addEventListener('click', () => injectCf(true, 'a→b'));
  $('#btn-inject-cf-delfirst').addEventListener('click', () => injectCf(false, 'b→a'));

  /* ---------------- 快照导入 / 导出 ---------------- */

  const snapshotArea = $('#snapshot-area');
  $('#btn-export').addEventListener('click', () => {
    const snap = editors.a.collab.exportSnapshot();
    snapshotArea.value = JSON.stringify(snap, null, 2);
    log('a', 'sys', `导出 A 协同快照：节点 ${snap.graph.nodes.length} / 端口 ${snap.graph.ports.length} / 连线 ${snap.graph.connections.length} / op ${snap.ops.length} / 墓碑 ${snap.tombstones.nodes.length + snap.tombstones.ports.length + snap.tombstones.connections.length}`);
  });
  $('#btn-import').addEventListener('click', () => {
    let bundle;
    try {
      bundle = JSON.parse(snapshotArea.value);
    } catch (err) {
      banner('a', '快照 JSON 解析失败：' + err.message, true);
      return;
    }
    try {
      const rA = editors.a.collab.importSnapshot(bundle);
      const rB = editors.b.collab.importSnapshot(bundle);
      queues['a→b'].length = 0;
      queues['b→a'].length = 0;
      released['a→b'].length = 0;
      released['b→a'].length = 0;
      log('sys', 'sys', `快照已导入并重建 A（${rA.nodeCount} 节点/${rA.portCount} 端口/${rA.connCount} 连线）与 B（${rB.nodeCount}/${rB.portCount}/${rB.connCount}）；重放快照内 opId 将全部去重。`);
      renderQueues();
      refreshStats();
      banner('a', '快照已导入两个编辑器，画布已按共享身份重建。', false);
      banner('b', '快照已导入两个编辑器，画布已按共享身份重建。', false);
    } catch (err) {
      banner('a', '快照导入失败：' + err.message, true);
    }
  });

  /* ---------------- 初始渲染 ---------------- */

  renderQueues();
  refreshStats();
  log('sys', 'sys', '示例就绪：两个 Drawflow 实例已挂载协同适配层，传输为页面内手动队列（无网络服务）。');
  log('sys', 'sys', '建议路径：A“添加节点”×2 → 拖动/连线 → 释放 A→B；或点击顶部演示序列按钮。');

  // 供 jsdom 冒烟 / 外部控制台驱动
  window.CollabExample = {
    editors, queues, released, DIRECTIONS,
    addNode, addPort, deleteSelectedNode, deleteSelectedConnection, undo,
    releaseOne, releaseAll, enqueue, injectOoo, injectCf,
    refreshStats, renderQueues, log,
  };
})();
