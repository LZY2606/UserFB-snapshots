// Dev helper: ensure every element id referenced by web/app.js exists in
// web/index.html. Run: node test/id-check.mjs
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const app = fs.readFileSync(path.join(root, 'web', 'app.js'), 'utf8');
const html = fs.readFileSync(path.join(root, 'web', 'index.html'), 'utf8');

const refs = [...app.matchAll(/\$\('([A-Za-z0-9_]+)'\)/g)].map((m) => m[1]);
const ids = new Set([...html.matchAll(/id="([A-Za-z0-9_]+)"/g)].map((m) => m[1]));
const missing = [...new Set(refs)].filter((r) => !ids.has(r));
console.log(`referenced ids: ${new Set(refs).size} | html ids: ${ids.size}`);
if (missing.length) {
  console.error('MISSING IDS:', missing.join(', '));
  process.exit(1);
}
console.log('ALL_IDS_PRESENT');
