// Shared assertion helper. Every assertion throws on failure; checks.mjs
// harnesses record the count of assertions that actually ran.

export function makeAssert() {
  let count = 0;
  const c = {
    get assertions() {
      return count;
    },
    equal(actual, expected, message) {
      count += 1;
      if (!deepEqual(actual, expected)) {
        throw new Error(`${message || 'equal'}\n  expected: ${fmt(expected)}\n  actual:   ${fmt(actual)}`);
      }
    },
    ok(condition, message) {
      count += 1;
      if (!condition) throw new Error(message || 'ok assertion failed');
    },
    deepEqual(actual, expected, message) {
      count += 1;
      if (!deepEqual(actual, expected)) {
        throw new Error(`${message || 'deepEqual'}\n  expected: ${fmt(expected)}\n  actual:   ${fmt(actual)}`);
      }
    },
  };
  return c;
}

function fmt(value) {
  try {
    return JSON.stringify(value);
  } catch {
    return String(value);
  }
}

function deepEqual(a, b) {
  if (Object.is(a, b)) return true;
  if (typeof a !== typeof b) return false;
  if (a == null || b == null) return a === b;
  if (typeof a === 'object') {
    if (Array.isArray(a) !== Array.isArray(b)) return false;
    if (Array.isArray(a)) return a.length === b.length && a.every((item, i) => deepEqual(item, b[i]));
    const ka = Object.keys(a).sort();
    const kb = Object.keys(b).sort();
    if (ka.join() !== kb.join()) return false;
    return ka.every((key) => deepEqual(a[key], b[key]));
  }
  return false;
}
