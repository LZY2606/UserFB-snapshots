const nodeAssert = require('node:assert');
const strictAssert = require('node:assert/strict');
let calls = 0;
for (const object of new Set([nodeAssert, strictAssert])) {
  for (const name of Object.keys(object)) {
    if (name === 'strict' || name === 'AssertionError' || typeof object[name] !== 'function') continue;
    const original = object[name];
    object[name] = function (...args) { calls++; return Reflect.apply(original, this, args); };
  }
}
require('node:test').after(() => { if (!calls) throw Error('No assertion method calls'); });
process.on('exit', () => console.log('ASSERT_METHOD_CALLS=' + calls));
