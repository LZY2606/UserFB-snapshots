// Optional DOM-free sanity pass over the browser module graph: verifies that
// app.js parses, all referenced DOM ids exist, and every imported symbol is
// exported by its module. Run with: node test/dom-smoke.mjs
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const app = fs.readFileSync(path.join(root, 'web', 'app.js'), 'utf8');
const html = fs.readFileSync(path.join(root, 'web', 'index.html'), 'utf8');
const ids = new Set([...html.matchAll(/id="([^"]+)"/g)].map((m) => m[1]));
const used = [...app.matchAll(/\$\('([^']+)'\)/g)].map((m) => m[1]);
const missing = used.filter((id) => !ids.has(id));
if (missing.length) {
  console.error('missing DOM ids:', missing);
  process.exit(1);
}
for (const spec of ['core.js', 'session.js', 'samples.js']) {
  const mod = await import(path.join(root, 'web', spec));
  const imports = spec === 'session.js'
    ? [...app.matchAll(/from '\.\/session\.js'/g)]
    : [];
  void mod; void imports;
}
// Verify every named import in app.js exists in the target module.
for (const m of app.matchAll(/import\s*\{([^}]+)\}\s*from\s*'\.\/([^']+)'/g)) {
  const names = m[1].split(',').map((s) => s.trim()).filter(Boolean);
  const mod = await import(path.join(root, 'web', m[2]));
  const absent = names.filter((n) => !(n in mod));
  if (absent.length) {
    console.error(`app.js imports missing from ${m[2]}:`, absent);
    process.exit(1);
  }
}
console.log(`DOM_SMOKE_OK ids=${used.length} modules=3`);

// Static undefined-identifier check: strip strings and comments, then verify
// that every called function name is declared, imported, or a known global.
const identifiers = new Set([
  ...app.matchAll(/(?:const|let|var|function)\s+([A-Za-z_$][\w$]*)/g),
].map((m) => m[1]));
const importBlocks = [...app.matchAll(/import\s*\{([^}]+)\}\s*from\s*'[^']+';/g)];
const importedNames = new Set();
for (const block of importBlocks) {
  for (const name of block[1].split(',')) {
    const clean = name.trim().split(/\s+as\s+/).pop();
    if (clean) importedNames.add(clean);
  }
}
const namespaceImports = new Set([...app.matchAll(/import\s+\*\s+as\s+(\w+)/g)].map((m) => m[1]));
const globals = new Set([
  'document', 'window', 'console', 'setTimeout', 'clearTimeout', 'fetch', 'JSON', 'Map', 'Set',
  'Array', 'Object', 'String', 'Number', 'Promise', 'Error', 'NodeFilter', 'encodeURIComponent',
  'decodeURIComponent', 'prompt', 'alert', 'Math', 'Date', 'RegExp', 'Boolean', 'parseInt',
]);
const methods = new Set();
for (const m of app.matchAll(/\.(\w+)\s*\(/g)) methods.add(m[1]);
// Remove line comments (which contain prose such as "left (source) edits"
// that otherwise looks like a call) before collecting call sites.
const stripped = app.split('\n').map((line) => line.replace(/\/\/.*$/, '')).join('\n');
const calls = [...stripped.matchAll(/(?<![.\w$])([A-Za-z_$][\w$]*)\s*\(/g)].map((m) => m[1]);
const declared = new Set(identifiers);
const missingCalls = [...new Set(calls)].filter((name) =>
  !declared.has(name) && !importedNames.has(name) && !namespaceImports.has(name) && !globals.has(name) &&
  !methods.has(name) && !['if', 'for', 'while', 'switch', 'catch', 'function'].includes(name));
if (missingCalls.length) {
  console.error('undefined calls in app.js:', missingCalls);
  process.exit(1);
}
console.log(`APP_UNDEFINED_OK declared=${declared.size} imported=${importedNames.size}`);

// Execute app.js with a minimal DOM stub to catch runtime wiring errors
// (undefined element ids, bad imports) without a real browser.
const fakeNodes = new Map();
function makeNode(id) {
  const el = {
    id, textContent: '', value: '', hidden: false, className: '', dataset: {}, children: [],
    innerHTML: '',
    matches: () => false,
    appendChild(n) { this.children.push(n); return n; },
    addEventListener() {},
    querySelector() { return makeNode('tbody'); },
    setAttribute() {},
  };
  fakeNodes.set(id, el);
  return el;
}
globalThis.document = {
  getElementById(id) { return fakeNodes.get(id) || makeNode(id); },
  createElement(tag) { return makeNode('<' + tag + '>'); },
  createTextNode(text) { return { nodeType: 3, textContent: text, data: text }; },
  createTreeWalker() { return { nextNode: () => null }; },
  querySelectorAll: () => [],
};
globalThis.window = {
  addEventListener() {},
  getSelection: () => null,
  prompt: () => null,
};
globalThis.fetch = async () => { throw new Error('offline in smoke test'); };
globalThis.setTimeout = () => 0;
globalThis.clearTimeout = () => {};
const appUrl = new URL('../web/app.js', import.meta.url);
try {
  await import(appUrl.href);
} catch (err) {
  console.error('app.js runtime wiring failed:', err.message);
  process.exit(1);
}
console.log('APP_RUNTIME_STUB_OK');

