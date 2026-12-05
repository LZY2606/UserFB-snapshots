// Regenerates lib/ from src/bodyScrollLock.js using the bundled TypeScript
// compiler (a Flow/TS-compatible transpile). Run: node task_support/build-lib.mjs
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const require = createRequire(import.meta.url);
const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, '..');
const ts = require('./typescript.cjs');

const srcPath = path.join(root, 'src/bodyScrollLock.js');
const src = fs.readFileSync(srcPath, 'utf8');
const common = { fileName: srcPath, target: ts.ScriptTarget.ES2017, removeComments: false, allowJs: true, esModuleInterop: true };

const esm = ts.transpileModule(src, { compilerOptions: { ...common, module: ts.ModuleKind.ESNext } }).outputText;
const cjs = ts.transpileModule(src, { compilerOptions: { ...common, module: ts.ModuleKind.CommonJS } }).outputText;

const header =
  '// Adopted and modified solution from Bohdan Didukh (2017)\n' +
  '// https://stackoverflow.com/questions/41594997/ios-10-safari-prevent-scrolling-behind-a-fixed-overlay-and-maintain-scroll-posi\n\n';

const umd = `(function (global, factory) {
  if (typeof define === "function" && define.amd) {
    define(['exports'], factory);
  } else if (typeof exports !== "undefined") {
    factory(exports);
  } else {
    var mod = { exports: {} };
    factory(mod.exports);
    global.bodyScrollLock = mod.exports;
  }
})(this, function (exports) {
  'use strict';

${cjs}
});
`;

fs.writeFileSync(path.join(root, 'lib/bodyScrollLock.esm.js'), header + esm);
fs.writeFileSync(path.join(root, 'lib/bodyScrollLock.es6.js'), header + esm);
fs.writeFileSync(path.join(root, 'lib/bodyScrollLock.js'), umd);
fs.writeFileSync(path.join(root, 'lib/bodyScrollLock.min.js'), umd);
console.log('built lib');
