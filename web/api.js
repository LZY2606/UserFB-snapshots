const STAGE_TOKEN_KEY = 'stagecue.token';
const STAGE_OPERATOR_KEY = 'stagecue.operator';

async function stageApi(path, {method = 'GET', body, token} = {}) {
  const headers = {};
  if (body !== undefined) headers['Content-Type'] = 'application/json';
  if (token) headers['X-Stage-Token'] = token;
  const res = await fetch(path, {
    method,
    headers,
    body: body === undefined ? undefined : JSON.stringify(body),
  });
  let payload;
  try { payload = await res.json(); } catch (_) { payload = null; }
  if (!res.ok || !payload || payload.ok !== true) {
    const err = new Error((payload && payload.error && payload.error.message) || `请求失败 (${res.status})`);
    err.code = payload && payload.error ? payload.error.code : 'network';
    err.status = res.status;
    err.snapshot = payload && payload.snapshot;
    throw err;
  }
  return payload;
}

// Control tokens live in sessionStorage so each browser window holds its own
// independent session. That is what makes the two-window takeover demo real:
// window B's takeover must leave window A's token truly stale.
function token() { return sessionStorage.getItem(STAGE_TOKEN_KEY) || ''; }
function setToken(t) {
  if (t) sessionStorage.setItem(STAGE_TOKEN_KEY, t);
  else sessionStorage.removeItem(STAGE_TOKEN_KEY);
}
function operatorName() { return sessionStorage.getItem(STAGE_OPERATOR_KEY) || ''; }
function setOperatorName(n) {
  if (n) sessionStorage.setItem(STAGE_OPERATOR_KEY, n);
  else sessionStorage.removeItem(STAGE_OPERATOR_KEY);
}
