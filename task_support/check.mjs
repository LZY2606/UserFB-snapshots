import strict from 'node:assert/strict';
const cases = new Map();
const required = ['states', 'late-attach', 'handoff', 'ancestry', 'cancel'];
export function scenario(name, body) {
  strict.ok(required.includes(name), `Unknown scenario: ${name}`);
  strict.equal(typeof body, 'function');
  strict.ok(!cases.has(name), `Duplicate scenario: ${name}`);
  cases.set(name, body);
}
export async function run() {
  strict.deepEqual([...cases.keys()].sort(), [...required].sort(), 'All five scenarios must be registered');
  const results = [];
  for (const [name, body] of cases) {
    let assertions = 0;
    const pending = [];
    const counted = fn => (...args) => {
      assertions++;
      const result = fn(...args);
      if (result && typeof result.then === 'function') pending.push(result);
      return result;
    };
    const assert = new Proxy(counted(strict), {
      get(target, key) {
        const value = strict[key];
        return typeof value === 'function' ? counted(value) : value;
      }
    });
    await body(assert);
    await Promise.all(pending);
    strict.ok(assertions > 0, `${name}: no assertions`);
    results.push({ name, assertions });
    console.log(`PASS ${name} assertions=${assertions}`);
  }
  return results;
}
