'use strict';
// Expand the project's original smash-style local imports without npm.
const fs = require('node:fs');
const path = require('node:path');
function bundle(root = path.resolve(__dirname, '../lib')) {
 const seen = new Set();
 function expand(file) {
  if (fs.existsSync(file) && fs.statSync(file).isDirectory()) file = path.join(file, 'index.js');
  if (!path.extname(file)) file += '.js';
  file = path.resolve(file);
  if (!file.startsWith(root + path.sep)) throw new Error('import outside lib');
  if (seen.has(file)) return '';
  seen.add(file);
  return fs.readFileSync(file, 'utf8').replace(/^\s*import\s+"([^"]+)";[ \t]*$/gm,
   (_, relative) => expand(path.resolve(path.dirname(file), relative)));
 }
 return expand(path.join(root, 'combine.js'));
}
exports.bundle = bundle;
if (require.main === module) {
 const output = path.resolve(process.argv[2] || 'dist/dockspawn.js');
 fs.mkdirSync(path.dirname(output), {recursive:true});
 fs.writeFileSync(output, bundle());
 console.log('built', output);
}
