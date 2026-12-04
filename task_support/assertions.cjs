const assert = require('node:assert');
const {syncBuiltinESMExports} = require('node:module');
let count = 0;
for (const obj of [assert, assert.strict]) {
  for (const key of Object.keys(obj)) {
    if (key === 'strict' || typeof obj[key] !== 'function' || /^[A-Z]/.test(key)) continue;
    const original = obj[key];
    obj[key] = function (...args) {count++; return Reflect.apply(original, this, args);};
  }
}
syncBuiltinESMExports();
process.on('exit', () => process.stdout.write(`TASK_ASSERTIONS ${count}\n`));
