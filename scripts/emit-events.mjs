#!/usr/bin/env node
// 随包事件脚本：把“桌面应用里发生的事件”投递到本地通知服务。
// 用法：
//   node scripts/emit-events.mjs --scenario demo
//   node scripts/emit-events.mjs --scenario burst
//   node scripts/emit-events.mjs --scenario action
//   node scripts/emit-events.mjs --scenario held
//   node scripts/emit-events.mjs --scenario late
//   node scripts/emit-events.mjs --json '{"id":"x1","docId":"doc-A","reason":"share","ttl":45000}'
// 可用 PORT 环境变量或 --port 指定服务端口（默认 8123）。
const args = process.argv.slice(2);
const portArg = args.indexOf('--port');
const PORT = portArg >= 0 ? Number(args[portArg + 1]) : Number(process.env.PORT || 8123);
const BASE = process.env.BASE_URL || `http://127.0.0.1:${PORT}`;

function ev(partial) {
  return {
    docId: 'doc-A',
    reason: 'share-request',
    kind: 'persistent',
    channels: ['persistent'],
    ttl: 60_000,
    version: 1,
    ...partial,
  };
}

const scenarios = {
  // 混合演示：短暂提示 + 可操作持久通知 + 普通持久通知
  demo: [
    ev({ id: 'demo-toast-1', kind: 'toast', channels: ['toast', 'persistent'], reason: 'sync-done', title: '同步完成', body: '文档已保存到本地', ttl: 45_000 }),
    ev({ id: 'demo-act-1', kind: 'action', channels: ['persistent'], reason: 'share-request', title: '共享请求待处理', body: '同事请求访问 doc-A', actionId: 'grant-access', actionLabel: '允许访问', ttl: 90_000, version: 3 }),
    ev({ id: 'demo-persist-1', kind: 'persistent', reason: 'conflict', title: '存在冲突副本', body: '请检查后合并', ttl: 120_000 }),
  ],
  // 30 秒聚合：同文档同原因的三条事件，身份各自保留
  burst: [
    ev({ id: 'burst-1', reason: 'mention', title: '提到你 #1', source: '脚本/burst' }),
    ev({ id: 'burst-2', reason: 'mention', title: '提到你 #2', source: '脚本/burst' }),
    ev({ id: 'burst-3', reason: 'mention', title: '提到你 #3', source: '脚本/burst' }),
  ],
  // 带版本和有效期的可操作事件
  action: [
    ev({ id: 'act-1', kind: 'action', reason: 'share-request', title: '共享请求', actionId: 'grant-access', actionLabel: '允许访问', ttl: 30_000, version: 2 }),
  ],
  // 被按住的迟到事件：先进入 held 队列，需要在控制面板手动释放
  held: [
    ev({ id: 'held-1', reason: 'offline-queue', title: '离线期间的事件（按住）', hold: true, source: '脚本/held' }),
    ev({ id: 'held-2', reason: 'offline-queue', title: '离线期间的事件（按住）', hold: true, source: '脚本/held' }),
  ],
  // 迟到事件：脚本自带一个较早的 createdAt，释放/接入后相对当前时钟已经迟到
  late: [
    ev({ id: 'late-1', reason: 'offline-queue', title: '迟到的离线事件', createdAt: Date.now() - 75_000, ttl: 60_000, source: '脚本/late' }),
  ],
};

async function post(path, payload, headers = {}) {
  const res = await fetch(`${BASE}${path}`, {
    method: 'POST',
    headers: { 'content-type': 'application/json', ...headers },
    body: JSON.stringify(payload),
  });
  if (!res.ok) throw new Error(`${path} -> HTTP ${res.status}: ${await res.text()}`);
  return res.json();
}

async function main() {
  const jsonIdx = args.indexOf('--json');
  let events;
  if (jsonIdx >= 0) {
    events = [JSON.parse(args[jsonIdx + 1])];
  } else {
    const sIdx = args.indexOf('--scenario');
    const name = sIdx >= 0 ? args[sIdx + 1] : 'demo';
    if (!scenarios[name]) {
      console.error(`未知场景: ${name}，可选: ${Object.keys(scenarios).join(', ')}`);
      process.exit(1);
    }
    events = scenarios[name];
  }
  const out = await post('/api/events', events);
  console.log(`已投递 ${events.length} 条事件 -> ${BASE}`);
  for (const r of out.results) {
    console.log(`  - ${r.event.id} [${r.held ? '进入按住队列' : '进入通知中心'}] ${r.event.docId}/${r.event.reason} v${r.event.version}`);
  }
}

main().catch((err) => {
  console.error('投递失败:', err.message);
  console.error('请确认本地服务已启动: npm start');
  process.exit(1);
});
