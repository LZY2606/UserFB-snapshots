'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
function group(name, body) {
 test(name, async t => {
  let checks = 0;
  const check = (condition, message) => { checks++; assert.ok(condition,message); };
  await body(check,t);
  assert.ok(checks > 0, 'group contains no assertions');
  console.log(`TASK_GROUP_DONE ${name} checks=${checks}`);
 });
}
module.exports = {group};
