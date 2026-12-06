// api.js —— 浏览器侧与 Go 中继通信：SSE 接收 + POST 发帧 + 控制台 REST。
// 仅在浏览器环境使用；Node 端的 e2e/scenario-sim 自己实现等价传输。

export async function postFrame(frame) {
  const res = await fetch('/api/frame', {
    method: 'POST',
    headers: { 'content-type': 'application/json' },
    body: JSON.stringify(frame),
  });
  let body = null;
  try { body = await res.json(); } catch { /* non-json */ }
  if (!res.ok || (body && body.ok === false)) {
    throw new Error(`POST /api/frame 失败 ${res.status}: ${JSON.stringify(body)}`);
  }
  return body;
}

/**
 * 连接角色 SSE。handlers: { frame, mirror, queue, presence, reset, open, error }
 * 返回 EventSource（页面卸载时可 close）。
 */
export function connectSSE(role, handlers = {}) {
  const es = new EventSource(`/events?role=${encodeURIComponent(role)}`);
  const on = (name, fn) => es.addEventListener(name, (e) => {
    let data = null;
    try { data = JSON.parse(e.data); } catch { data = e.data; }
    fn?.(data, e);
  });
  on('hello', (d) => handlers.hello?.(d));
  on('frame', (d) => handlers.frame?.(d));
  on('mirror', (d) => handlers.mirror?.(d));
  on('queue', (d) => handlers.queue?.(d));
  on('presence', (d) => handlers.presence?.(d));
  on('reset', (d) => handlers.reset?.(d));
  es.addEventListener('error', (e) => {
    handlers.error?.(e);
    // EventSource 会自动重连；这里只通知 UI。
  });
  return es;
}

async function getJSON(url) {
  const res = await fetch(url);
  if (!res.ok) throw new Error(`GET ${url} -> ${res.status}`);
  return res.json();
}

async function postJSON(url, body) {
  const res = await fetch(url, {
    method: 'POST',
    headers: { 'content-type': 'application/json' },
    body: body === undefined ? '{}' : JSON.stringify(body),
  });
  const data = await res.json().catch(() => null);
  if (!res.ok || (data && data.ok === false)) {
    throw new Error(`POST ${url} -> ${res.status}: ${JSON.stringify(data)}`);
  }
  return data;
}

export const api = {
  status: () => getJSON('/api/status'),
  queue: () => getJSON('/api/queue'),
  frames: (limit = 100) => getJSON(`/api/frames?limit=${limit}`),
  setAuto: (auto) => postJSON('/api/queue/auto', { auto }),
  releaseOne: (qid) => postJSON(`/api/queue/${encodeURIComponent(qid)}/release`),
  dropOne: (qid) => postJSON(`/api/queue/${encodeURIComponent(qid)}/drop`),
  releaseAll: (order = 'arrival') => postJSON('/api/queue/release-all', { order }),
  resetSession: () => postJSON('/api/session/reset'),
};

/** 极简时间戳格式化。 */
export function hhmmss(ts = Date.now()) {
  const d = new Date(ts);
  const p = (n) => String(n).padStart(2, '0');
  return `${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}.${String(d.getMilliseconds()).padStart(3, '0')}`;
}
