// Generates the classic-script build of the shared scenario suite used by
// test/selection/contracts-page.html, so the real-Chrome regression page works
// from file:// without ES-module fetch restrictions.
//
// Usage: node test/selection/build-browser-assets.mjs
//
// The authoritative source is scenarios.mjs (ESM, consumed by
// task_support/contracts.mjs). It has no imports and a single exported
// function, so the browser build only strips the `export` keyword and exposes
// the function on `window`.

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const sourcePath = path.join(here, 'scenarios.mjs');
const outPath = path.join(here, 'scenarios-browser.js');

const source = fs.readFileSync(sourcePath, 'utf8');
const transformed = source.replace(
  /^export\s+function\s+runSelectionScenarios\s*\(/m,
  'function runSelectionScenarios('
);

if (transformed === source) {
  throw new Error('Could not find the expected exported runSelectionScenarios function');
}

const banner = '/* AUTO-GENERATED from scenarios.mjs by build-browser-assets.mjs — do not edit. */\n';
const footer = '\nif (typeof window !== \'undefined\') {\n' +
  '  window.runSelectionScenarios = runSelectionScenarios;\n' +
  '}\n';

fs.writeFileSync(outPath, banner + transformed + footer, 'utf8');
console.log('wrote ' + path.relative(process.cwd(), outPath) + ' (' + (banner + transformed + footer).length + ' bytes)');
