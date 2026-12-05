// quantity-api.mjs — browser client for the JDK QuantityServer (/api/validate, /api/config).
// Uses only the browser fetch API; no libraries. The component itself works without this
// client (offline core); the settings page wires it as the injected validator.

/**
 * @param {string} baseUrl e.g. '' for same origin (http://127.0.0.1:8080) or a full origin.
 * @param {{delayMs?: number, delayFor?: (payload:object)=>number}} [options]
 *   Optional artificial latency, used by the demo to observe the version gate with
 *   out-of-order responses. `delayFor` may return a per-request delay.
 */
export function createQuantityApi(baseUrl = '', options = {}) {
  const delayMs = options.delayMs ?? 0;
  const delayFor = options.delayFor ?? null;

  async function post(path, payload) {
    const delay = delayFor ? delayFor(payload) : delayMs;
    if (delay > 0) {
      await new Promise((resolve) => setTimeout(resolve, delay));
    }
    const response = await fetch(`${baseUrl}${path}`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json; charset=utf-8' },
      body: JSON.stringify(payload),
    });
    let data = null;
    try {
      data = await response.json();
    } catch {
      throw new Error(`服务器返回了无法解析的响应（HTTP ${response.status}）`);
    }
    if (!response.ok) {
      throw new Error(data?.message || `HTTP ${response.status}`);
    }
    return data;
  }

  return {
    /** Validates {text, unit, decimals, version, session, maxTextLength, ...}. */
    validate(payload) {
      return post('/api/validate', payload);
    },
    /** Converts an exact mm rational {mm:{num,den}} to a target unit. */
    convert(payload) {
      return post('/api/convert', payload);
    },
    async config() {
      const response = await fetch(`${baseUrl}/api/config`, { headers: { Accept: 'application/json' } });
      if (!response.ok) throw new Error(`/api/config HTTP ${response.status}`);
      return response.json();
    },
  };
}
