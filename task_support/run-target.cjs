const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const {pathToFileURL} = require('node:url');
const load = require('./source-loader.cjs');

(async () => {
  const target = path.join(__dirname, 'overlay_cases.mjs');
  if (!fs.existsSync(target)) throw new Error('Missing task_support/overlay_cases.mjs');
  const cases = await import(pathToFileURL(target).href);
  assert.equal(typeof cases.run, 'function', 'Export async run(context)');
  const api = await load();
  for (const group of ['scopes', 'ownership', 'integration']) {
    let checks = 0;
    const check = (actual, expected, message) => {
      assert.equal(typeof message, 'string', 'Supply an assertion label');
      assert.deepStrictEqual(actual, expected, message);
      checks++;
    };
    await cases.run({...api, check, group});
    assert.ok(checks >= 6, group + ' must make at least six comparisons');
    console.log('TARGET_GROUP_OK', group, checks);
  }
  console.log('TARGET_OK');
})().catch(error => {console.error(error); process.exitCode = 1;});
