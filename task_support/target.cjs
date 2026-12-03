const fs = require('node:fs');
const path = require('node:path');
const cp = require('node:child_process');
const assert = require('node:assert/strict');
const target = path.resolve('test/task-contract.cjs');
assert(fs.existsSync(target), 'Create test/task-contract.cjs');
assert(fs.statSync(target).size > 0, 'Empty contract file');
let checked = 0;
let finished = false;
const pending = new Set();
const check = (condition, message) => { assert.equal(finished, false, 'check after completion'); assert(condition, message); checked++; };
const run = async (name, callback) => {
  assert.equal(typeof name, 'string'); assert(name.length > 0); assert(!pending.has(name), 'duplicate case'); pending.add(name);
  const before = checked;
  await callback(check);
  assert(checked > before, 'case has no successful assertions: '+name);
  pending.delete(name);
};
process.on('exit', () => { if (!finished) { process.stderr.write('Contract did not complete\n'); process.exitCode = 1; } });
(async () => {
  const contract = require(target);
  assert.equal(typeof contract, 'function', 'Export an async function receiving {run}');
  await contract({run});
  assert.equal(pending.size, 0, 'Unawaited cases');
  assert(checked >= 8, 'At least eight actual successful assertions required');
  cp.execFileSync(process.execPath, [path.join(__dirname, 'baseline.cjs')], {stdio:'inherit'});
  finished = true;
  console.log('CONTRACT_OK assertions='+checked);
})().catch(error => { console.error(error); process.exitCode = 1; });
