const assert = require('node:assert/strict');
const analyze = require('../index.js');
assert.equal(analyze(/a?b/), true);
assert.equal(analyze('a?|b?'), true);
assert.equal(analyze('a?|b?', { limit: 1 }), false);
assert.equal(analyze('('), false);
console.log('REGEX_BASELINE valid fixed forms and legacy limit');
