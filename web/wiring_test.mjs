// Static wiring check: the browser page's controls all exist and the module
// references only elements present in index.html. Runs without a browser.
import fs from 'node:fs';
import assert from 'node:assert/strict';

const html = fs.readFileSync(new URL('./index.html', import.meta.url), 'utf8');
const js = fs.readFileSync(new URL('./app.js', import.meta.url), 'utf8');

const ids = new Set([...html.matchAll(/id="([^"]+)"/g)].map((m) => m[1]));
const referenced = new Set([...js.matchAll(/el\('([^']+)'\)/g)].map((m) => m[1]));

let ok = true;
for (const id of referenced) {
  if (!ids.has(id)) {
    console.error('app.js references missing element id:', id);
    ok = false;
  }
}
assert.ok(ok, 'all app.js element ids exist in index.html');

// The sample page must display real received content and confirmed bytes, not
// a synthetic progress bar.
assert.match(html, /id="received-payload"/);
assert.match(html, /id="confirmed-bytes"/);
assert.doesNotMatch(html, /<progress|progress[- ]bar/i);
assert.match(html, /id="queue-table"/);
assert.match(html, /id="sequence-list"/);
console.log('UI_WIRING_OK ids=' + ids.size);
