// 命令行宿主：同一份 InspectionHost 的终端入口，便于没有浏览器时验证。
//
// 用法：node src/host/cli.mjs <命令> [参数...]
//   pause
//   roots
//   expand <handle> [--inherited]
//   eval <handle> <key>
//   pending
//   apply <replyId> <pauseId>
//   release <replyId> <pauseId>
//   resume
//   metrics
//   demo
//
// 每次进程只执行一条命令（宿主是无状态的命令行快照），"demo" 会跑一遍
// 完整教学流程并打印每一步的 getter 调用计数。

import {InspectionHost} from './session.mjs';
import {CallMetrics} from '../core/metrics.js';

function print(value) {
  process.stdout.write(JSON.stringify(value, null, 2) + '\n');
}

function buildHost() {
  return new InspectionHost();
}

function runDemo() {
  const metrics = new CallMetrics();
  const host = new InspectionHost({metrics});
  const out = [];
  const step = (label, data) => out.push({step: label, ...data});

  const p1 = host.beginPause();
  step('暂停', {pauseId: p1.pauseId, roots: p1.roots.map((r) => `#${r.handle} ${r.label}`)});

  const counter = host.expand(1);
  step('展开计数器对象（未求值）', {
    properties: counter.own.map((item) => ({
      key: item.key,
      kind: item.descriptor.kind,
      state: item.descriptor.state ?? item.descriptor.value?.summary,
    })),
    getterCalls: host.metricsReport().total,
  });

  const cycle = host.expand(2);
  step('展开循环引用对象', {
    refs: cycle.own.filter((item) => item.descriptor?.value?.object).map((item) => ({
      key: item.key,
      childHandle: item.childHandle,
      circular: item.circular,
      backRef: item.backRef?.path,
    })),
  });

  const inherited = host.expand(3, {includeInherited: true});
  step('展开继承对象', {
    groups: inherited.inherited.groups.map((g) => ({level: g.level, keys: g.items.map((i) => i.key), shadowed: g.items.filter((i) => i.shadowedByOwn).map((i) => i.key)})),
  });

  const beforeEval = host.metricsReport().total;
  const evalReply = host.evaluate(4, 'mutator');
  step('求值副作用 getter', {
    value: evalReply.value?.summary,
    getterDelta: evalReply.getterCallsDelta,
    refresh: evalReply.refresh,
    totalBefore: beforeEval,
    totalAfter: host.metricsReport().total,
  });

  const throwReply = host.evaluate(4, 'thrower');
  step('求值抛错 getter', {state: throwReply.state, error: throwReply.error});

  const released = host.releaseReply(evalReply.replyId, p1.pauseId);
  step('手动释放副作用回复', {released, treeUnchanged: true});

  host.resume();
  const p2 = host.beginPause();
  const late = host.deliverLateReply({requestPause: p1.pauseId, currentPause: p2.pauseId, handle: 1});
  step('旧回复迟到（句柄号相同）', late);

  print(out);
}

function main(argv) {
  const [command, ...rest] = argv;
  if (!command || command === 'help') {
    process.stdout.write(`用法：node src/host/cli.mjs <命令> [参数]\n命令：pause roots expand eval pending apply release resume metrics demo\n`);
    return 0;
  }
  if (command === 'demo') { runDemo(); return 0; }

  // 单命令模式：为了可重复，先暂停再执行目标命令。
  const host = buildHost();
  if (command === 'pause') { print(host.beginPause()); return 0; }
  if (command === 'resume') { print(host.resume()); return 0; }
  if (command === 'metrics') { print(host.metricsReport()); return 0; }
  const pause = host.beginPause();
  switch (command) {
    case 'roots': print({pauseId: pause.pauseId, roots: pause.roots}); return 0;
    case 'expand': print(host.expand(Number(rest[0]), {includeInherited: rest.includes('--inherited')})); return 0;
    case 'eval': print(host.evaluate(Number(rest[0]), rest[1])); return 0;
    case 'pending': print(host.pendingReplies()); return 0;
    case 'apply': print(host.applyReply(Number(rest[0]), rest[1] ?? null)); return 0;
    case 'release': print(host.releaseReply(Number(rest[0]), rest[1] ?? null)); return 0;
    default:
      process.stderr.write(`未知命令：${command}\n`);
      return 1;
  }
}

process.exitCode = main(process.argv.slice(2));
