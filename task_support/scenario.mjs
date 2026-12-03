import test from 'node:test';
import assert from 'node:assert/strict';

// A scenario must execute real checks before it can pass.
export function scenario(name, body) {
  return test(name, async () => {
    let checks = 0;
    await body({
      check(value, message) { checks++; assert.ok(value, message); },
      equal(actual, expected, message) { checks++; assert.deepStrictEqual(actual, expected, message); }
    });
    assert.ok(checks > 0, `scenario ${name} executed no checks`);
  });
}
