/*
 * Locate jsdom for the local verification scripts: first the repository's
 * own node_modules, then the task runtime tools (.runtime-tools) used by the
 * environment smoke harness, then a globally resolvable jsdom.
 */
'use strict';

var path = require('path');
var repoRoot = path.join(__dirname, '..');

var candidates = [
    path.join(repoRoot, 'node_modules', 'jsdom'),
    path.join(repoRoot, '.runtime-tools', 'node_modules', 'jsdom')
];

var mod = null;
var i;
for (i = 0; i < candidates.length; i++) {
    try {
        mod = require(candidates[i]);
        break;
    } catch (e) {
        mod = null;
    }
}
if (!mod) {
    try {
        mod = require('jsdom');
    } catch (e) {
        mod = null;
    }
}
if (!mod || !mod.JSDOM) {
    throw new Error('jsdom not found. Run `npm install --no-save jsdom` or provide .runtime-tools/node_modules/jsdom.');
}

module.exports = mod;
