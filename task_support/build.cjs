'use strict';
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const root = path.resolve(__dirname, '..');
let sources;
vm.runInNewContext(fs.readFileSync(path.join(root, 'build/fragments/source-references.js'), 'utf8'), {
  knockoutDebugCallback(files) { sources = files; }
});
if (!Array.isArray(sources) || !sources.length) throw Error('source list missing');
const fragments = 'build/fragments/';
const files = [fragments+'extern-pre.js', fragments+'amd-pre.js', ...sources,
  fragments+'amd-post.js', fragments+'extern-post.js'];
const body = files.map(file => fs.readFileSync(path.join(root, file), 'utf8')).join('\n');
const version = JSON.parse(fs.readFileSync(path.join(root, 'package.json'), 'utf8')).version;
fs.mkdirSync(path.join(root, '.task-build'), { recursive: true });
fs.writeFileSync(path.join(root, '.task-build/knockout.cjs'),
  '(function(){\nvar DEBUG = true;\n'+body.replace('##VERSION##', version)+'\n})();\n');
fs.copyFileSync(path.join(root, '.task-build/knockout.cjs'), path.join(root, '.task-build/knockout.js'));
console.log('BUILD_OK modules='+sources.length+' version='+version);
