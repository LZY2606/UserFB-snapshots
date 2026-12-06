// Static contract check between the page and app.js: every element id the UI
// code looks up must exist in index.html. Run with `node test/browser-demo.mjs`.
import {readFileSync} from 'node:fs';
import {fileURLToPath} from 'node:url';
import path from 'node:path';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const html = readFileSync(path.join(root, 'web/index.html'), 'utf8');
const app = readFileSync(path.join(root, 'web/app.js'), 'utf8');

const htmlIds = new Set([...html.matchAll(/\bid="([^"]+)"/g)].map((m) => m[1]));
const lookups = [...app.matchAll(/\$\('([^']+)'\)/g)].map((m) => m[1]);
const missing = [...new Set(lookups)].filter((id) => !htmlIds.has(id));

if (missing.length > 0) {
  console.error('app.js references ids missing from index.html:', missing.join(', '));
  process.exit(1);
}

console.log(`BROWSER_CONTRACT_OK ids=${lookups.length} html=${htmlIds.size}`);
