// scripts/check-dom-ids.mjs — static consistency check between index.html and
// app.js: every element id the app looks up must exist in the markup.
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const html = fs.readFileSync(path.join(root, 'web', 'index.html'), 'utf8');
const app = fs.readFileSync(path.join(root, 'web', 'app.js'), 'utf8');

const htmlIds = new Set([...html.matchAll(/id="([^"]+)"/g)].map((m) => m[1]));
const refIds = new Set([...app.matchAll(/\$\('([^']+)'\)/g)].map((m) => m[1]));
const missing = [...refIds].filter((id) => !htmlIds.has(id));

console.log(`html ids=${htmlIds.size} app $() refs=${refIds.size}`);
if (missing.length) {
  console.error('MISSING IDS:', missing.join(', '));
  process.exit(1);
}
console.log('DOM_IDS_OK');

// Ensure the key test/demo hooks are present in the rendered markup logic.
const hooks = [
  ['hex-rows', 'hex row host'],
  ['ascii-rows', 'ascii row host'],
  ['previewSlot', 'nib preview class logic'],
  ['nonprint', 'non-printable dot class'],
  ['row-tail', 'eof tail class'],
  ['__HEX_TRAINER__', 'debug handle'],
];
for (const [needle, label] of hooks) {
  if (!app.includes(needle)) {
    console.error(`MISSING HOOK: ${label} (${needle})`);
    process.exit(1);
  }
}
console.log('DOM_HOOKS_OK');
