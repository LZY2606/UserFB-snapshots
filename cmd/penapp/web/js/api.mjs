// Thin client for the Go configuration API.
//
// Out-of-order save responses are handled on two layers:
//   1. every save carries expectedVersion, so the server rejects a stale
//      request with HTTP 409 and never overwrites a newer published config;
//   2. the client only applies a response whose version is newer than the
//      newest version it has already observed, so a late in-flight response
//      cannot roll the UI back to an older published configuration.

export class ConfigApi {
  constructor(base = '') {
    this.base = base;
    // device id -> newest version this client has observed/published.
    this.known = new Map();
  }

  async request(path, options = {}) {
    const res = await fetch(this.base + path, {
      headers: { 'Content-Type': 'application/json' },
      ...options,
    });
    const body = await res.json().catch(() => ({}));
    if (!res.ok) {
      const err = new Error(body.error || `HTTP ${res.status}`);
      err.status = res.status;
      err.body = body;
      throw err;
    }
    return body;
  }

  listDevices() {
    return this.request('/api/devices');
  }

  latest(deviceId) {
    return this.request(`/api/devices/${encodeURIComponent(deviceId)}`);
  }

  history(deviceId) {
    return this.request(`/api/devices/${encodeURIComponent(deviceId)}/history`);
  }

  version(deviceId, version) {
    return this.request(`/api/devices/${encodeURIComponent(deviceId)}/versions/${version}`);
  }

  // save publishes one new version. Returns {status, config}:
  //   status 'published'  -> applied and newest
  //   status 'stale'      -> late response, server's newer config wins;
  //                          the returned current config should be reloaded
  //   status 'conflict'   -> expectedVersion did not match (409)
  async save(deviceId, payload) {
    const expectedVersion = this.known.get(deviceId) ?? payload.expectedVersion ?? 0;
    let response;
    try {
      response = await this.request(`/api/devices/${encodeURIComponent(deviceId)}/config`, {
        method: 'POST',
        body: JSON.stringify({ ...payload, expectedVersion }),
      });
    } catch (err) {
      if (err.status === 409) {
        const current = await this.latest(deviceId).catch(() => null);
        if (current) this.known.set(deviceId, current.version);
        return { status: 'conflict', error: err, current };
      }
      throw err;
    }
    const newest = this.known.get(deviceId) ?? 0;
    if (response.version <= newest) {
      // A response to an older save arrived after a newer one was applied.
      return { status: 'stale', config: response, ignored: true };
    }
    this.known.set(deviceId, response.version);
    return { status: 'published', config: response };
  }

  // observe records a version seen through reads, without publishing.
  observe(config) {
    const newest = this.known.get(config.deviceId) ?? 0;
    if (config.version > newest) this.known.set(config.deviceId, config.version);
  }
}
