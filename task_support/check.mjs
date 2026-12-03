import test from 'node:test';
import assert from 'node:assert/strict';
export function scenario(name, body) {
  test(name, async () => {
    let count = 0;
    const check = new Proxy(assert, {get(target, key) {
      const value = Reflect.get(target, key);
      return typeof value === 'function' ? (...args) => {count++; return value(...args);} : value;
    }, apply(target, receiver, args) {count++; return Reflect.apply(target, receiver, args);}});
    await body(check); assert(count > 0, 'Scenario must execute assertions');
    console.log('TASK_CASE ' + name + ' ' + count);
  });
}
