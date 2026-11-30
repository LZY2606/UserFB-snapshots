'use strict';
const assert = require('node:assert/strict');
const path = require('node:path');
async function main() {
  const target = require(path.resolve(process.argv[2]));
  assert.equal(typeof target.run, 'function', 'export run(check) from the regression module');
  let checks = 0;
  const check = (condition, message) => {
    checks += 1;
    assert.ok(condition, message);
  };
  await target.run(check);
  assert.ok(checks > 0, 'the regression executed no content assertions');
  console.log('TASK_REVIEW_COMPLETE checks=' + checks);
}
main().catch(error => {
  console.error(error);
  process.exitCode = 1;
});
