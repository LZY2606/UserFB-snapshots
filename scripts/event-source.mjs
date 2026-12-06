// Bundled event source. This is the only producer of notifications: the
// app never talks to the network or an account. `emit-events.mjs` drives it
// as a standalone process; the server can also pull from it for the demo
// panel via the "script" endpoint.
//
// Fields intentionally exercise the product rules:
//   - same docId + reasonId within 30s => aggregated, identities kept
//   - one toast kind and one persistent kind for the SAME event identity
//     (see pair e1 below) to prove toast close != persistent read
//   - expiresAt in absolute ms so tests can jump the clock past it
//   - a late copy of an earlier event to exercise the release queue

const base = 1_700_000_000_000; // stable epoch so specs are deterministic

export function makeEvent(index, now = base) {
  const t = now;
  const minute = 60_000;
  const specs = [
    {
      id: 'e1', docId: 'doc-invoice', reasonId: 'invoice-ready',
      kind: 'persistent', persistent: true, toast: true,
      title: '发票已生成', detail: '2026-12 月度发票可下载',
      source: 'billing-script', createdAt: t, expiresAt: t + 3 * minute
    },
    {
      id: 'e2', docId: 'doc-invoice', reasonId: 'invoice-ready',
      kind: 'persistent', title: '发票已更新', detail: '发票包含新的税额明细',
      source: 'billing-script', createdAt: t + 5_000, expiresAt: t + 3 * minute
    },
    {
      id: 'e3', docId: 'doc-invoice', reasonId: 'invoice-ready',
      kind: 'persistent', title: '发票再次更新', detail: '补充了付款分期的信息',
      source: 'billing-script', createdAt: t + 10_000, expiresAt: t + 3 * minute
    },
    {
      id: 'e4', docId: 'doc-invoice', reasonId: 'invoice-ready',
      kind: 'persistent', title: '发票归档提醒', detail: '旧发票将在归档窗口后移除',
      source: 'billing-script', createdAt: t + 45_000, expiresAt: t + 3 * minute
    },
    {
      id: 'e5', docId: 'doc-report', reasonId: 'export-failed',
      kind: 'persistent', title: '导出失败', detail: '网络抖动导致导出中断，可重试',
      source: 'export-script', createdAt: t + 2_000, expiresAt: t + 10 * minute
    },
    {
      id: 'e6', docId: 'doc-report', reasonId: 'export-failed',
      kind: 'persistent', title: '导出重试成功', detail: '第二次导出已完成',
      source: 'export-script', createdAt: t + 20_000, expiresAt: t + 10 * minute
    },
    {
      id: 'toast1', docId: 'doc-report', reasonId: 'sync-tick',
      kind: 'toast', persistent: false, toast: true,
      title: '同步完成', detail: '短暂提示：文档已同步',
      source: 'sync-script', createdAt: t, expiresAt: t + 8_000
    },
    // Same identity as e1 by convention: a toast for the same document and
    // reason. Closing it must NOT mark the persistent event read.
    {
      id: 'toast-e1', docId: 'doc-invoice', reasonId: 'invoice-ready',
      kind: 'toast', persistent: false, toast: true, toastFor: 'e1',
      title: '发票已生成（提示）', detail: '点击查看通知中心',
      source: 'billing-script', createdAt: t, expiresAt: t + 8_000
    }
  ];
  return JSON.parse(JSON.stringify(specs[index % specs.length]));
}

export const EVENT_COUNT = 8;
