import { run } from 'node:test';
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
const root = new URL('../', import.meta.url);
const { target, groups } = JSON.parse(readFileSync(new URL('contract.json', import.meta.url)));
const file = fileURLToPath(new URL(target, root));
let source;
try { source = readFileSync(file, 'utf8'); } catch { console.error(`Missing ${target}`); process.exit(1); }
if (!source.trim() || !source.includes('scenario')) { console.error('No scenarios'); process.exit(1); }
const passed = new Set();
let failed = 0;
const stream = run({files: [file], concurrency: 1, timeout: 30000});
for await (const event of stream) {
  if (event.type === 'test:stdout' || event.type === 'test:stderr') process.stdout.write(event.data.message);
  if (event.type === 'test:fail') { failed++; console.error(event.data.name, event.data.details?.error); }
  if (event.type === 'test:pass' && !event.data.skip && !event.data.todo && event.data.nesting === 0) {
    passed.add(event.data.name);
    console.log(`PASS ${event.data.name}`);
  }
}
const missing = groups.filter(group => !passed.has(group));
if (failed || missing.length) { console.error(JSON.stringify({failed, missing})); process.exitCode = 1; }
else console.log('TARGET_SCENARIOS_OK');
