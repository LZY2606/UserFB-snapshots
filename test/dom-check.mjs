import fs from 'node:fs';

const html = fs.readFileSync('internal/webassets/static/index.html', 'utf8');
const js = fs.readFileSync('internal/webassets/static/app.js', 'utf8');
const htmlIds = new Set([...html.matchAll(/id="([^"]+)"/g)].map((m) => m[1]));
const jsIds = [...js.matchAll(/\$\('([^']+)'\)/g)].map((m) => m[1]);
const missing = [...new Set(jsIds)].filter((id) => !htmlIds.has(id));
console.log('JS-referenced ids missing in HTML:', missing.length ? missing : 'none');
if (missing.length) process.exit(1);

// Every example button referenced in HTML must exist in the JS map.
const buttons = [...html.matchAll(/data-example="([^"]+)"/g)].map((m) => m[1]);
const missingExamples = buttons.filter((b) => !js.includes(`${b}:`) && !js.includes(`'${b}'`));
console.log('example buttons without JS payload:', missingExamples.length ? missingExamples : 'none');
if (missingExamples.length) process.exit(1);
console.log('DOM_CHECK_OK');
