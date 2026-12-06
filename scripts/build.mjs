// Reproducible build for the four published bundles without the original
// Babel toolchain: the TypeScript compiler shipped in task_support lowers the
// source to ES5, and terser (installed outside the repo) produces the min build.
// Run with: node scripts/build.mjs
import { createRequire } from 'node:module';
import { readFileSync, writeFileSync, mkdirSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import path from 'node:path';

const require = createRequire(import.meta.url);
const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const ts = require('../task_support/typescript.cjs');

const srcPath = path.join(root, 'src/bodyScrollLock.js');
const source = readFileSync(srcPath, 'utf8');
const libDir = path.join(root, 'lib');
mkdirSync(libDir, { recursive: true });

const transpile = (target, module) =>
  ts.transpileModule(source, {
    fileName: srcPath,
    compilerOptions: {
      target,
      module,
      esModuleInterop: true,
      allowJs: true,
      removeComments: false,
    },
  }).outputText;

// bodyScrollLock.es6.js: modern syntax, ESM exports (the Babel "es6" build only
// stripped Flow types; the source is already plain ESM).
writeFileSync(path.join(libDir, 'bodyScrollLock.es6.js'), source);

// bodyScrollLock.esm.js: ES5 syntax with ESM named exports.
const esm = transpile(ts.ScriptTarget.ES5, ts.ModuleKind.ESNext);
writeFileSync(path.join(libDir, 'bodyScrollLock.esm.js'), esm);

// bodyScrollLock.js: ES5 CommonJS body wrapped in the historical UMD prelude.
const cjsBody = transpile(ts.ScriptTarget.ES5, ts.ModuleKind.CommonJS);
const umd = `(function (global, factory) {
  if (typeof define === "function" && define.amd) {
    define(['exports'], factory);
  } else if (typeof exports !== "undefined") {
    factory(exports);
  } else {
    var mod = {
      exports: {}
    };
    factory(mod.exports);
    global.bodyScrollLock = mod.exports;
  }
})(this, function (exports) {
${cjsBody
  .split('\n')
  .map(line => (line === '"use strict";' ? "  'use strict';" : `  ${line}`))
  .join('\n')}
});
`;
writeFileSync(path.join(libDir, 'bodyScrollLock.js'), umd);

// bodyScrollLock.min.js: minified UMD. terser lives outside the repo (see
// BSL_TOOLS); require() resolves its package entry point like the old
// uglify-js build step did.
const { minify } = require(
  process.env.BSL_TOOLS
    ? path.join(process.env.BSL_TOOLS, 'terser')
    : path.resolve(root, '../cache/bsl-tools/node_modules/terser')
);
const minified = await minify(umd, {
  compress: { unused: true, dead_code: true },
  mangle: { reserved: ['require', 'exports'] },
});
if (minified.error) throw minified.error;
writeFileSync(path.join(libDir, 'bodyScrollLock.min.js'), minified.code + '\n');

console.log('BUILD_OK lib/bodyScrollLock.{es6,esm,js,min.js}');
