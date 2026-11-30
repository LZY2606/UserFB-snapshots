const assert = require('node:assert/strict')
const { test } = require('node:test')
function group (name, body) {
  return test(name, async t => {
    let checks = 0
    await body((condition, message) => {
      assert.ok(condition, message)
      ++checks
    })
    assert.ok(checks > 0, name + ' executed no assertions')
    t.diagnostic('TASK_GROUP_DONE ' + name + ' checks=' + checks)
  })
}
module.exports = { group }
