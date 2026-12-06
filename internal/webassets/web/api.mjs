// api.mjs —— 浏览器与 Go 后端之间的唯一通信入口。
export async function call(payload) {
  const res = await fetch('/api', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(payload),
  });
  const data = await res.json();
  if (!data.ok) throw new Error(data.error || `HTTP ${res.status}`);
  return data.result;
}

export const api = {
  tree: (parentId = '') => call({ op: 'tree', parentId }),
  load: (parentId) => call({ op: 'load', parentId }),
  pause: () => call({ op: 'pause' }),
  resume: () => call({ op: 'resume' }),
  intent: (nodeId, intent) => call({ op: 'intent', nodeId, intent }),
  move: (nodeId, newParentId) => call({ op: 'move', nodeId, newParentId }),
  addNode: (nodeId, parentId, name, kind) =>
    call({ op: 'add-node', nodeId, parentId, name, kind: kind || 'component' }),
  exportSelection: () => call({ op: 'export' }),
  restoreIntents: (intents) => call({ op: 'restore-intents', intents }),
  restoreSnapshot: (doc) => call({ op: 'restore-snapshot', intents: doc.intents, nodes: doc.knownNodes }),
  reset: () => call({ op: 'reset' }),
  seedDemo: () => call({ op: 'seed-demo' }),
};
