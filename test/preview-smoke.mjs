// Character-level sanity for the static preview files: the HTML references the
// script/style it needs and the app module parses as an ES module.
import fs from 'node:fs';
import path from 'node:path';
import { execFileSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
for (const [file, needle] of [
  ['web/index.html', 'src="app.js"'],
  ['web/index.html', 'href="style.css"'],
  ['web/index.html', '<!doctype html>'],
]) {
  if (!fs.readFileSync(path.join(root, file), 'utf8').includes(needle)) {
    console.error(`${file} missing ${needle}`);
    process.exit(1);
  }
}
execFileSync(process.execPath, ['--check', path.join(root, 'web', 'app.js')]);
execFileSync(process.execPath, ['--check', path.join(root, 'web', 'core.js')]);
execFileSync(process.execPath, ['--check', path.join(root, 'web', 'session.js')]);
execFileSync(process.execPath, ['--check', path.join(root, 'web', 'samples.js')]);
console.log('PREVIEW_SMOKE_OK');
