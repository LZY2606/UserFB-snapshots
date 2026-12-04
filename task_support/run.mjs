import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import {fileURLToPath, pathToFileURL} from 'node:url';
import {createHost} from './host.mjs';
const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const target = path.join(root, "tests/boundary-wires.mjs");
assert.ok(fs.existsSync(target), 'Missing production exercise: ' + target);
const {cases} = await import(pathToFileURL(target));
assert.ok(Array.isArray(cases) && cases.length >= 4, 'Need nonempty test groups');
const names = new Set(cases.map(item => item.name));
for (const required of ["crossings", "projection", "transfer", "history"]) assert.ok(names.has(required), 'Missing group: ' + required);
assert.equal(names.size, cases.length, 'Duplicate group name');
let total = 0;
for (const item of cases) {
  assert.equal(typeof item.run, 'function', 'Missing case function');
  let checks = 0;
  const check = (condition, message) => { checks++; assert.ok(condition, message); };
  await item.run({check, createHost});
  assert.ok(checks >= 2, 'No real checks in group: ' + item.name);
  total += checks;
  console.log('PASS ' + item.name + ' assertions=' + checks);
}
const demo = path.join(root, "javascript/examples/boundary-wires.html");
assert.ok(fs.existsSync(demo) && fs.readFileSync(demo, 'utf8').length > 100, 'Missing browser example');
console.log('TARGET_OK groups=' + cases.length + ' assertions=' + total);
