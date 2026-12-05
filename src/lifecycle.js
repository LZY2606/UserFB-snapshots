/*
 * Lightweight connect/disconnect hook registry for component hosts.
 *
 * The template engine registers hooks here (for example live theme bindings),
 * and the element lifecycle in `define.js` invokes them alongside the regular
 * cache connect/disconnect flow. The same path works for `mount()` targets,
 * which call the element prototype callbacks directly.
 */

const hooksMap = new WeakMap();

export function addLifecycleHooks(host, hooks) {
  let hooksSet = hooksMap.get(host);
  if (!hooksSet) {
    hooksSet = new Set();
    hooksMap.set(host, hooksSet);
  }

  hooksSet.add(hooks);

  return () => {
    hooksSet.delete(hooks);
  };
}

export function connectElement(host) {
  const hooksSet = hooksMap.get(host);
  if (hooksSet) {
    for (const hooks of hooksSet) {
      if (hooks.connect) hooks.connect();
    }
  }
}

export function disconnectElement(host) {
  const hooksSet = hooksMap.get(host);
  if (hooksSet) {
    for (const hooks of hooksSet) {
      if (hooks.disconnect) hooks.disconnect();
    }
  }
}
