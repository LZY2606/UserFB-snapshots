/* Shared client for the two browser windows.
 *
 * Drag sessions live on the Go server; the browser only draws the simulated
 * drag gesture and relays user intent. No operating-system drag API is used:
 * pointerdown/pointermove/pointerup on the simulated source card stand in for
 * a native drag.
 */
(function () {
  "use strict";

  const state = {
    sessionId: null,
    session: null,
    pendingCancel: null,
  };

  async function api(method, path, body) {
    const res = await fetch(path, {
      method,
      headers: body === undefined ? {} : { "Content-Type": "application/json" },
      body: body === undefined ? undefined : JSON.stringify(body),
    });
    let data = {};
    try {
      data = await res.json();
    } catch (_) {
      data = {};
    }
    if (!res.ok) {
      const err = new Error(data.error || res.status + " " + res.statusText);
      err.status = res.status;
      err.data = data;
      throw err;
    }
    return data;
  }

  // Local lightweight metadata: what the source window publishes before any
  // export work exists. Bytes is an estimate from the selection length; the
  // actual fragment is produced by the server only after an accept.
  function fragmentMetadata(title, formats) {
    return {
      title,
      source: "source",
      formats: formats || ["application/x-fragment", "text/plain"],
      bytes: 4096,
    };
  }

  window.DND = { api, state, fragmentMetadata };
})();
