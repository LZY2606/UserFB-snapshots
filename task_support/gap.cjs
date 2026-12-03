const assert = require('node:assert/strict');
const {runtime} = require('./runtime.cjs');
const {createjs} = runtime();
assert.equal(typeof createjs.FocusBridge, 'undefined');
console.log('GAP_OK FocusBridge is absent in original sources');
