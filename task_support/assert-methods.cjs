'use strict';
const assert = require('node:assert');
const {syncBuiltinESMExports} = require('node:module');
let count = 0;
const names = ['ok','equal','notEqual','strictEqual','notStrictEqual','deepEqual','notDeepEqual','deepStrictEqual','notDeepStrictEqual','throws','doesNotThrow','rejects','doesNotReject','match','doesNotMatch','ifError'];
for (const api of new Set([assert,assert.strict])) {
  for (const name of names) {
    if(typeof api[name] !== 'function') continue;
    const original = api[name];
    api[name] = function(...args) { count++; return Reflect.apply(original,this,args); };
  }
}
syncBuiltinESMExports();
process.on('exit',()=>process.stdout.write(`ASSERT_METHOD_CALLS=${count}\n`));
