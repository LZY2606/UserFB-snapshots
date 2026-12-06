// Controllable demos. Each demo is a list of server events plus narration.
// tests run the same list through a fresh DialogHost; the UI replays the
// same list one event at a time against the live host.

import {DialogHost} from './engine.mjs';

const W = (id, label) => ({event: {type: 'window-open', id, label}, note: `打开应用窗口 ${label}`});
const REQ = (requestId, window, extra = {}, note = '') => ({
  event: {type: 'request-create', requestId, window, ...extra},
  note: note || `窗口 ${window} 收到确认请求 ${requestId}`,
});
const IN = (requestId, value, note = '') => ({
  event: {type: 'input', requestId, value},
  note: note || `在 ${requestId} 中输入内容（不提交）`,
});
const CLICK = (requestId, kind = 'confirm', note = '') => ({
  event: {type: 'click', requestId, kind},
  note: note || `${requestId} 点击${kind === 'confirm' ? '确认' : '取消'}`,
});
const WAIT = (from, to, note = '') => ({
  event: {type: 'wait', from, to},
  note: note || `登记等待边 ${from}→${to}`,
});
const TO = (requestId, note = '') => ({
  event: {type: 'timeout', requestId},
  note: note || `${requestId} 触发超时事件`,
});

const DEMOS = {
  nested: {
    title: '嵌套正常返回',
    description:
      '父请求 p 的确认框里点“帮助”打开显式子框 h。p 仍在等待；h 正常确认后结果交回 p，p 继续且原输入保留。',
    steps: [
      W('A', '应用窗口 A'),
      W('B', '应用窗口 B'),
      REQ('p', 'A', {title: '发布确认', body: '确认发布到生产环境？'}, '窗口 A 的插件请求 p'),
      IN('p', 'prod-1', '用户在 p 中输入“prod-1”'),
      REQ('h', 'A', {parent: 'p', title: '帮助：参数说明', body: '子对话框，声明父请求 p'}, 'p 的确认框里点击“帮助”，显式子对话框 h 嵌套打开'),
      IN('h', 'help-note', '在 h 中输入说明内容'),
      CLICK('h', 'confirm', 'h 点击确认：结果交回父请求 p'),
      CLICK('p', 'confirm', '父框 p 继续，随后点击确认'),
    ],
  },
  cycle: {
    title: '跨窗等待成环',
    description:
      'a→b、b→c 已登记；新增 c→a 会闭环 a→b→c→a，因此只拒绝这一次等待。c 的对话框与已输入内容保持不变。',
    steps: [
      W('A', '应用窗口 A'),
      W('B', '应用窗口 B'),
      REQ('a', 'A', {title: '甲请求'}, '窗口 A 的顶层请求 a'),
      REQ('b', 'B', {title: '乙请求'}, '窗口 B 的顶层请求 b'),
      REQ('c', 'A', {parent: 'a', title: '丙请求（a 的显式子对话框）'}, 'a 内嵌套显式子请求 c（可越过 a 的串行位置）'),
      IN('c', 'keep-this-draft', '在 c 中输入内容（环路拒绝后必须保留）'),
      WAIT('a', 'b', 'a 等待另一窗口的请求 b：登记 a→b'),
      WAIT('b', 'c', 'b 等待 c：登记 b→c'),
      WAIT('c', 'a', 'c 尝试等待 a：新增边闭环，必须拒绝'),
    ],
  },
  close: {
    title: '关闭窗口取消',
    description:
      '只取消归该窗口所有的请求；等待方收到可区分的 dependency-cancelled，不当作确认。其他窗口无关请求保持不变。',
    steps: [
      W('A', '应用窗口 A'),
      W('B', '应用窗口 B'),
      REQ('p', 'A', {title: 'A 的父请求'}, '窗口 A 的请求 p'),
      IN('p', 'preserved-draft', 'p 中输入内容'),
      REQ('pc', 'A', {parent: 'p', title: 'p 的子框'}, 'p 打开显式子框 pc'),
      IN('pc', 'child-draft', 'pc 中输入内容'),
      REQ('q', 'B', {title: 'B 的等待者'}, '窗口 B 的请求 q'),
      IN('q', 'q-draft', 'q 中输入内容'),
      REQ('r', 'B', {title: 'B 的无关请求'}, '窗口 B 的无关请求 r（排队中）'),
      WAIT('q', 'p', 'q 等待另一窗口的请求 p：登记 q→p'),
      {event: {type: 'window-close', window: 'A'}, note: '关闭窗口 A：只取消 p 与 pc；等待者 q 收到 dependency-cancelled'},
    ],
  },
  late: {
    title: '超时与迟到点击',
    description:
      '服务端事件序号先到者裁决：seq 1 的超时先结束 r；seq 2 的确认点击迟到，被记录为忽略，不产生第二次完成。',
    steps: [
      W('A', '应用窗口 A'),
      REQ('r', 'A', {title: '限时确认'}, '窗口 A 的请求 r'),
      IN('r', 'typed-before-timeout', '用户在 r 中输入内容'),
      {event: {type: 'timeout', requestId: 'r'}, note: 'seq 先到：r 超时，唯一终态 timedout'},
      {event: {type: 'click', requestId: 'r', kind: 'confirm'}, note: 'seq 后到：确认点击迟到，必须被忽略'},
      {event: {type: 'click', requestId: 'r', kind: 'cancel'}, note: '另一迟到点击同样被忽略'},
    ],
  },
};

export function demoCatalog() {
  return Object.entries(DEMOS).map(([name, d]) => ({
    name,
    title: d.title,
    description: d.description,
    stepCount: d.steps.length,
  }));
}

export function buildDemo(name) {
  const demo = DEMOS[name];
  if (!demo) throw new Error(`unknown demo: ${name}`);
  return {
    name,
    title: demo.title,
    description: demo.description,
    steps: demo.steps.map((s) => ({event: {...s.event}, note: s.note})),
  };
}

// Runs the demo to completion on a fresh host. Used by tests and as the
// authoritative target state the UI replays towards.
export function runDemo(name) {
  const built = buildDemo(name);
  const host = new DialogHost();
  const results = [];
  const events = built.steps.map((s) => s.event);
  const perEvent = host.feed(events);
  built.steps.forEach((step, i) => {
    results.push({note: step.note, event: step.event, result: perEvent[i]});
  });
  return {
    ...built,
    results,
    state: host.snapshot(),
    narrative: narrate(name, host),
  };
}

function narrate(name, host) {
  const snap = host.snapshot();
  const r = (id) => snap.requests.find((x) => x.id === id);
  if (name === 'nested') {
    return [
      `p 初始输入 draft=${JSON.stringify(r('p').draft)}，状态=${r('p').state}`,
      `h 作为 p 的子框：parent=${r('h').parent}，lastChildResult=${JSON.stringify(r('p').lastChildResult)}`,
      `最终 p.status=${r('p').status}，p.value=${JSON.stringify(r('p').value)}`,
    ];
  }
  if (name === 'cycle') {
    return [
      `现有等待边：${snap.edges.map((e) => e.from + '→' + e.to).join('、')}`,
      `环路：${snap.lastCycle ? snap.lastCycle.cycle.join('→') : '无'}`,
      `c 仍为 active，draft=${JSON.stringify(r('c').draft)}`,
    ];
  }
  if (name === 'close') {
    return [
      `A 中请求终态：p=${r('p').status}/${r('p').reason}，pc=${r('pc').status}/${r('pc').reason}`,
      `等待者 q：${r('q').status}/${r('q').reason}（不是 confirmed）`,
      `无关请求 r：state=${r('r').state}（不受影响）`,
    ];
  }
  if (name === 'late') {
    const rr = r('r');
    return [
      `r.status=${rr.status} @seq ${rr.resultSeq}，completed=${rr.completed}`,
      `迟到点击记录：${rr.ignored.map((x) => x.type + '@' + x.seq + ':' + x.reason).join('；')}`,
      `draft 保留：${JSON.stringify(rr.draft)}`,
    ];
  }
  return [];
}
