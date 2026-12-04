/**
 * Scripted, deterministic demonstrations. They drive the very same DialogBroker
 * the web UI uses, so the browser buttons and the Node checks exercise identical
 * code. A scenario assumes the broker has just been reset.
 */

function tick(broker) {
  return broker.lastSeq + 1;
}

function requestById(broker, id) {
  return broker.snapshot().requests.find((r) => r.id === id);
}

function scenarioNormal(broker) {
  const steps = [];
  const p = broker.enqueue(
    {
      id: 'p',
      windowId: 'win-a',
      title: '发布确认',
      message: '插件请求确认是否按当前计划发布。',
      draft: '发布计划：周四 14:00，负责人 小周',
    },
    tick(broker),
  );
  steps.push({seq: p.seq, action: '创建父请求 p（窗口 A），输入草稿'});

  const c = broker.enqueue(
    {
      id: 'c',
      windowId: 'win-a',
      parentId: 'p',
      title: '发布检查清单（子框）',
      message: '帮助按钮弹出的子确认框，父请求明确声明了它。',
      draft: '已核对 3/4 项，剩余回滚脚本',
    },
    tick(broker),
  );
  steps.push({seq: c.seq, action: '在 p 中打开显式子请求 c（越过 p 的串行等待）'});

  const early = broker.settle('p', 'confirm', tick(broker));
  steps.push({
    seq: early.seq,
    action: early.ok ? '过早确认父框 p' : `过早确认父框 p 被拒绝（子框 ${early.childId} 未关闭）`,
  });

  const childClick = broker.settle('c', 'confirm', tick(broker));
  steps.push({seq: childClick.seq, action: '确认子框 c，结果交回父框 p'});

  const parentClick = broker.settle('p', 'confirm', tick(broker));
  steps.push({seq: parentClick.seq, action: '子框结束后父框继续，确认 p'});

  const snap = broker.snapshot();
  const child = snap.requests.find((r) => r.id === 'c');
  const parent = snap.requests.find((r) => r.id === 'p');
  return {
    name: 'normal',
    title: '嵌套正常返回',
    steps,
    assertions: [
      early.ok === false && early.reason === 'child-still-open',
      child.status === 'settled' && child.terminal.kind === 'confirm',
      parent.childResults.length === 1 &&
        parent.childResults[0].confirmed === true &&
        parent.childResults[0].childId === 'c',
      parent.status === 'settled' &&
        parent.terminal.kind === 'confirm' &&
        parent.draft === '发布计划：周四 14:00，负责人 小周',
    ],
    detail: '父框在子框关闭前不能继续；子框确认后结果写回父框，父框保留草稿并完成。',
  };
}

function scenarioCounterexample(broker) {
  const steps = [];
  broker.enqueue(
    {
      id: 'p',
      windowId: 'win-b',
      title: '覆盖确认',
      message: '父确认框，草稿不能被清空。',
      draft: '保留这段输入：目标文件 重要配置.json',
    },
    tick(broker),
  );
  const c = broker.enqueue(
    {
      id: 'c',
      windowId: 'win-b',
      parentId: 'p',
      title: '子框：冲突说明',
      message: '帮助按钮弹出的子框，用户选择取消。',
      draft: '子框草稿也会保留',
    },
    tick(broker),
  );
  steps.push({seq: broker.lastSeq, action: '创建父请求 p 与子请求 c'});

  const result = broker.settle('c', 'cancel', tick(broker));
  steps.push({seq: result.seq, action: '用户取消子框 c'});

  const snap = broker.snapshot();
  const parent = snap.requests.find((r) => r.id === 'p');
  const child = snap.requests.find((r) => r.id === 'c');
  const receipt = parent.childResults[0];
  return {
    name: 'counterexample',
    title: '子框取消交回父框（不当作确认）',
    steps,
    assertions: [
      child.terminal.kind === 'cancel' && child.terminal.confirmed === false,
      receipt && receipt.cancelled === true && receipt.confirmed === false,
      parent.status === 'open' && parent.terminal === null,
      parent.draft === '保留这段输入：目标文件 重要配置.json',
    ],
    detail: '父框收到的是取消结果（cancelled:true），保持打开，原输入未被清空。',
  };
}

function scenarioRecovery(broker) {
  const steps = [];
  const r = broker.enqueue(
    {id: 'r', windowId: 'win-a', title: '超时与点击竞态', message: '按服务端事件序号裁决。'},
    tick(broker),
  );
  steps.push({seq: r.seq, action: '创建请求 r'});

  const timeoutResult = broker.timeout('r', tick(broker));
  steps.push({seq: timeoutResult.seq, action: '服务端超时事件（序号较小，先到）'});

  const lateClick = broker.settle('r', 'confirm', tick(broker));
  steps.push({seq: lateClick.seq, action: '用户点击确认（迟到，序号较大）'});

  const snap = broker.snapshot();
  const req = snap.requests.find((x) => x.id === 'r');
  return {
    name: 'recovery',
    title: '迟到的点击（超时已完成）',
    steps,
    assertions: [
      timeoutResult.ok === true && timeoutResult.terminal.kind === 'timeout',
      lateClick.ok === false && lateClick.late === true,
      req.terminal.kind === 'timeout' && req.terminal.confirmed === false,
      req.terminal.seq === timeoutResult.seq,
      snap.stats.terminals === 1,
    ],
    detail: 'r 只以 timeout 完成一次；迟到的 confirm 被记录为 late，无第二次终态。',
  };
}

function scenarioCycle(broker) {
  const steps = [];
  broker.enqueue(
    {
      id: 'a',
      windowId: 'win-a',
      title: '窗口 A：导出报告',
      message: '等待窗口 B 的确认。',
      draft: 'A 窗口草稿：导出全部章节',
    },
    tick(broker),
  );
  broker.enqueue(
    {
      id: 'b',
      windowId: 'win-b',
      title: '窗口 B：覆盖确认',
      message: '等待本次帮助子框的结果。',
      draft: 'B 窗口草稿：只覆盖附录',
    },
    tick(broker),
  );
  const c = broker.enqueue(
    {
      id: 'c',
      windowId: 'win-b',
      parentId: 'b',
      title: '子框 C：跨窗说明',
      message: '子框明确声明了父请求 b，可越过 b 的串行等待。',
      draft: 'C 子框草稿：需要 A 的只读结果',
    },
    tick(broker),
  );
  steps.push({seq: broker.lastSeq, action: '创建 a（窗口A）、b（窗口B）与其子请求 c'});

  const ab = broker.wait('a', 'b', tick(broker));
  steps.push({seq: ab.seq, action: '登记跨窗等待边 a→b'});
  const bc = broker.wait('b', 'c', tick(broker));
  steps.push({seq: bc.seq, action: '登记等待边 b→c（同一窗口，b 在等自己的子框）'});

  const blocked = broker.wait('c', 'a', tick(broker));
  steps.push({
    seq: blocked.seq,
    action: `尝试 c→a，拒绝并显示环路 ${blocked.cycle?.display ?? ''}`,
  });

  const snap = broker.snapshot();
  const byId = Object.fromEntries(snap.requests.map((x) => [x.id, x]));
  return {
    name: 'cycle',
    title: '跨窗口等待环路（拒绝新边）',
    steps,
    assertions: [
      blocked.ok === false && blocked.reason === 'cycle',
      blocked.cycle.display === 'a→b→c→a',
      ab.ok === true && bc.ok === true,
      byId.c.status === 'open' && byId.c.terminal === null,
      byId.c.draft === 'C 子框草稿：需要 A 的只读结果',
      byId.a.waitOn === 'b' && byId.b.waitOn === 'c',
      byId.c.waitOn === null,
      snap.waitEdges.length === 2,
    ],
    detail: '只拒绝新增的 c→a；a、b、c 三个框和全部草稿保持原样，已有两条边保留。',
  };
}

function scenarioClose(broker) {
  const steps = [];
  broker.enqueue(
    {
      id: 'x',
      windowId: 'win-a',
      title: '窗口 A 请求 x',
      message: '窗口 A 拥有。',
      draft: 'x 草稿：即将被窗口关闭取消',
    },
    tick(broker),
  );
  broker.enqueue(
    {
      id: 'z',
      windowId: 'win-a',
      title: '窗口 A 排队请求 z',
      message: '同窗口 FIFO 中的另一个请求。',
      draft: 'z 草稿',
    },
    tick(broker),
  );
  broker.enqueue(
    {
      id: 'y',
      windowId: 'win-b',
      title: '窗口 B 请求 y',
      message: '正在等待窗口 A 的 x。',
      draft: 'y 草稿：必须保留',
    },
    tick(broker),
  );
  broker.enqueue(
    {
      id: 'q',
      windowId: 'win-b',
      title: '窗口 B 无关请求 q',
      message: '不属于窗口 A。',
      draft: 'q 草稿',
    },
    tick(broker),
  );
  steps.push({seq: broker.lastSeq, action: '创建 x、z（窗口A）与 y、q（窗口B）'});

  const edge = broker.wait('y', 'x', tick(broker));
  steps.push({seq: edge.seq, action: '登记跨窗等待 y→x'});

  const closed = broker.closeWindow('win-a', tick(broker));
  steps.push({
    seq: closed.seq,
    action: `关闭窗口 A，取消其拥有的 ${closed.cancelledRequestIds.join('、')}`,
  });

  const snap = broker.snapshot();
  const byId = Object.fromEntries(snap.requests.map((r) => [r.id, r]));
  return {
    name: 'close-window',
    title: '关闭窗口只取消归它拥有的请求',
    steps,
    assertions: [
      closed.cancelledRequestIds.length === 2 &&
        closed.cancelledRequestIds.includes('x') &&
        closed.cancelledRequestIds.includes('z'),
      byId.x.terminal.kind === 'window-closed' && byId.x.terminal.confirmed === false,
      byId.z.terminal.kind === 'window-closed',
      byId.q.status === 'queued' && byId.q.terminal === null,
      byId.y.status === 'open' && byId.y.terminal === null,
      byId.y.waitResolutions.length === 1 &&
        byId.y.waitResolutions[0].outcome === 'cancelled-window-closed' &&
        byId.y.waitResolutions[0].confirmed === false,
      byId.y.draft === 'y 草稿：必须保留',
      snap.waitEdges.length === 0,
    ],
    detail: 'x、z 以 window-closed 取消；y 收到可区分的 cancelled-window-closed 而非确认，y 与 q 仍打开且草稿保留。',
  };
}

function scenarioFifo(broker) {
  const steps = [];
  for (const id of ['f1', 'f2', 'f3']) {
    broker.enqueue(
      {id, windowId: 'win-a', title: `排队请求 ${id}`, draft: `${id} 草稿`},
      tick(broker),
    );
  }
  steps.push({seq: broker.lastSeq, action: '同窗口依次创建 f1、f2、f3'});
  const s0 = broker.snapshot();
  const first = broker.settle('f1', 'confirm', tick(broker));
  steps.push({seq: first.seq, action: '确认 f1，f2 自动出队'});
  const s1 = broker.snapshot();
  return {
    name: 'fifo',
    title: '同窗口无关请求按到达顺序串行',
    steps,
    assertions: [
      s0.requests.find((r) => r.id === 'f1').status === 'open',
      s0.requests.find((r) => r.id === 'f2').status === 'queued',
      s0.requests.find((r) => r.id === 'f3').status === 'queued',
      s1.requests.find((r) => r.id === 'f2').status === 'open',
      s1.requests.find((r) => r.id === 'f3').status === 'queued',
    ],
    detail: 'f1 完成后才轮到 f2，f3 继续排队。',
  };
}

export const SCENARIOS = {
  normal: scenarioNormal,
  counterexample: scenarioCounterexample,
  recovery: scenarioRecovery,
  cycle: scenarioCycle,
  'close-window': scenarioClose,
  fifo: scenarioFifo,
};

export const SCENARIO_ORDER = ['normal', 'counterexample', 'recovery', 'cycle', 'close-window', 'fifo'];

export function runScenario(name, broker) {
  const fn = SCENARIOS[name];
  if (!fn) throw new TypeError(`unknown scenario: ${name}`);
  return fn(broker);
}
