/**
 * peer.js —— 同源标签之间的存在登记与事件广播。
 *
 * IndexedDB 的 blocked 事件本身不携带「是哪个标签/连接在阻塞」。
 * 这里用 localStorage 心跳登记表 + BroadcastChannel 让同一源的标签
 * 互相公布自己持有的 IndexedDB 连接，从而在 blocked 时给出可核对的
 * 阻塞来源（界面会注明这是基于心跳登记的推断，而非浏览器直接上报）。
 */

const REGISTRY_KEY = 'idb-inspector:peers:v1';
const CHANNEL_NAME = 'idb-inspector:peers:v1';
const HEARTBEAT_MS = 1000;
const STALE_MS = 6000;

export function makeTabId() {
  if (globalThis.crypto?.randomUUID) return globalThis.crypto.randomUUID();
  return `tab-${Date.now().toString(36)}-${Math.random().toString(36).slice(2, 10)}`;
}

export function shortId(id) {
  return String(id || '').replace(/^tab-/, '').slice(0, 8);
}

function readRegistry() {
  try {
    const raw = localStorage.getItem(REGISTRY_KEY);
    if (!raw) return {};
    const parsed = JSON.parse(raw);
    return parsed && typeof parsed === 'object' ? parsed : {};
  } catch {
    return {};
  }
}

function writeRegistry(registry) {
  try {
    localStorage.setItem(REGISTRY_KEY, JSON.stringify(registry));
  } catch {
    /* 隐私模式等场景下 localStorage 不可写：退化为仅 BroadcastChannel */
  }
}

function prune(registry, now) {
  for (const [id, peer] of Object.entries(registry)) {
    if (!peer || typeof peer.lastSeen !== 'number' || now - peer.lastSeen > STALE_MS) delete registry[id];
  }
  return registry;
}

export function createPeerRegistry({ role, label }) {
  const tabId = makeTabId();
  const now = Date.now();
  /** @type {{tabId:string,role:'inspector'|'writer',label:string,startedAt:number,lastSeen:number,connections:Array}} */
  const self = {
    tabId,
    role,
    label,
    startedAt: now,
    lastSeen: now,
    connections: [],
  };

  const listeners = new Set();
  let channel = null;
  try {
    channel = new BroadcastChannel(CHANNEL_NAME);
    channel.onmessage = (event) => {
      const msg = event.data;
      if (!msg || typeof msg !== 'object') return;
      for (const fn of listeners) {
        try {
          fn(msg, 'channel');
        } catch {
          /* 单个监听者异常不影响登记 */
        }
      }
    };
  } catch {
    channel = null;
  }

  function snapshot() {
    const registry = prune(readRegistry(), Date.now());
    // 始终把自己放进快照（即使 localStorage 不可写）。
    registry[tabId] = JSON.parse(JSON.stringify(self));
    return Object.values(registry).sort((a, b) => a.startedAt - b.startedAt);
  }

  function publish() {
    self.lastSeen = Date.now();
    const registry = prune(readRegistry(), Date.now());
    registry[tabId] = JSON.parse(JSON.stringify(self));
    writeRegistry(registry);
  }

  function emitLocalPeers() {
    const peers = snapshot();
    for (const fn of listeners) {
      try {
        fn({ type: 'peers', peers }, 'registry');
      } catch {
        /* ignore */
      }
    }
  }

  // 其它标签的 localStorage 变更 -> 刷新列表。
  function onStorage(event) {
    if (event.key === REGISTRY_KEY || event.key === null) emitLocalPeers();
  }
  window.addEventListener('storage', onStorage);

  publish();
  emitLocalPeers();
  const heartbeat = setInterval(() => {
    publish();
    emitLocalPeers();
  }, HEARTBEAT_MS);

  function removeSelf() {
    clearInterval(heartbeat);
    window.removeEventListener('storage', onStorage);
    try {
      const registry = readRegistry();
      delete registry[tabId];
      writeRegistry(registry);
    } catch {
      /* ignore */
    }
    try {
      channel?.postMessage({ type: 'bye', tabId });
      channel?.close();
    } catch {
      /* ignore */
    }
  }
  window.addEventListener('pagehide', removeSelf);
  window.addEventListener('beforeunload', removeSelf);

  return {
    tabId,
    role,
    get label() {
      return self.label;
    },
    setLabel(next) {
      self.label = String(next || self.label);
      publish();
      emitLocalPeers();
    },
    /** 更新本标签持有的 IDB 连接清单：[{db, version, stores:[], purpose, since}] */
    setConnections(connections) {
      self.connections = (connections || []).map((c) => ({
        db: c.db,
        version: c.version,
        stores: Array.isArray(c.stores) ? [...c.stores] : [],
        purpose: c.purpose || 'open',
        since: c.since || Date.now(),
      }));
      publish();
      emitLocalPeers();
    },
    snapshot,
    subscribe(fn) {
      listeners.add(fn);
      // 订阅后立即给一次当前快照。
      fn({ type: 'peers', peers: snapshot() }, 'registry');
      return () => listeners.delete(fn);
    },
    post(message) {
      try {
        channel?.postMessage({ ...message, from: tabId, at: Date.now() });
      } catch {
        /* ignore */
      }
    },
    destroy: removeSelf,
  };
}

/**
 * 从 peer 快照中推断某个库的阻塞来源：
 * 其它标签里登记了「仍打开着该库连接」的 peer。
 * 返回按最近心跳排序的候选来源。
 */
export function findBlockerPeers(peers, dbName, selfTabId) {
  return (peers || [])
    .filter((p) => p.tabId !== selfTabId)
    .filter((p) => Array.isArray(p.connections) && p.connections.some((c) => c.db === dbName))
    .map((p) => ({
      ...p,
      blockingConnections: p.connections.filter((c) => c.db === dbName),
      heartbeatAgeMs: Date.now() - (p.lastSeen || 0),
    }))
    .sort((a, b) => a.lastSeen - b.lastSeen);
}

/** 把阻塞来源渲染成 HTML 行（转义后使用）。 */
export function blockerSourceRows(blockers) {
  if (!blockers.length) {
    return [
      {
        html: '<div class="blocker-empty">心跳登记中没有发现其它持有该库连接的标签。<br>可能是连接刚刚关闭、登记心跳尚未刷新，或阻塞来自浏览器内部请求。</div>',
      },
    ];
  }
  return blockers.map((p) => ({
    html: `
      <div class="blocker-row" data-tab="${escapeHtml(p.tabId)}">
        <div class="blocker-head">
          <span class="role-badge role-${p.role}">${p.role === 'writer' ? '写入标签' : '检查器标签'}</span>
          <strong>${escapeHtml(p.label)}</strong>
          <code class="tab-id">#${escapeHtml(shortId(p.tabId))}</code>
          <span class="heartbeat" data-age="${p.heartbeatAgeMs}">心跳 ${Math.round(p.heartbeatAgeMs / 100) / 10}s 前</span>
        </div>
        <ul class="blocker-conns">
          ${p.blockingConnections
            .map(
              (c) => `<li>持有库 <code>${escapeHtml(c.db)}</code> 的 v${c.version} 连接（用途：${escapeHtml(c.purpose)}；仓：${(c.stores || []).map(escapeHtml).join('、') || '—'}）</li>`,
            )
            .join('')}
        </ul>
      </div>`,
  }));
}

export function escapeHtml(value) {
  return String(value ?? '')
    .replaceAll('&', '&amp;')
    .replaceAll('<', '&lt;')
    .replaceAll('>', '&gt;')
    .replaceAll('"', '&quot;')
    .replaceAll("'", '&#39;');
}
