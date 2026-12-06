// Small JSON API client for the local server. All calls are same-origin.

async function req(method, url, body) {
  const res = await fetch(url, {
    method,
    headers: body === undefined ? undefined : {'content-type': 'application/json'},
    body: body === undefined ? undefined : JSON.stringify(body)
  });
  const data = await res.json().catch(() => ({}));
  if (!res.ok && !(data && data.lost)) {
    throw Object.assign(new Error(data.message || data.error || res.statusText), {status: res.status, data});
  }
  return data;
}

export const api = {
  getState: () => req('GET', '/api/state'),
  ingest: (payload) => req('POST', '/api/ingest', payload),
  clock: (payload) => req('POST', '/api/clock', payload),
  releaseLate: () => req('POST', '/api/late/release'),
  read: (eventIds, groupVersion) => req('POST', '/api/read', {eventIds, groupVersion}),
  clear: (eventIds, groupVersion, groupId, replyDelayMs) =>
    req('POST', '/api/clear', {eventIds, groupVersion, groupId, replyDelayMs}),
  restore: (token) => req('POST', '/api/restore', {token}),
  closeToast: (eventId) => req('POST', '/api/toast/close', {eventId}),
  action: (payload) => req('POST', '/api/action', payload),
  reset: () => req('POST', '/api/reset'),
  async scriptEvents({indexes, late}) {
    const q = new URLSearchParams();
    if (late) q.set('late', '1');
    if (Array.isArray(indexes) && indexes.length === 1) q.set('index', String(indexes[0]));
    const res = await fetch('/api/script-events?' + q.toString());
    return res.json();
  }
};
