/*
 * Minimal synchronous test runner for tests/date-group.js (mocha/expect.js
 * style). The repository's canonical runner is mocha/testling; this shim lets
 * the suite run in plain Node when the mocha CLI toolchain is unavailable.
 * Usage: node scripts/run-date-group-tests.cjs
 */
'use strict';

var path = require('path');
var expect = require('expect.js');

var suites = [];
var current = null;

global.expect = expect;
global.describe = function (name, fn) {
    var suite = { name: name, tests: [] };
    suites.push(suite);
    current = suite;
    fn();
    current = null;
};
global.it = function (name, fn) {
    current.tests.push({ name: name, fn: fn });
};

require(path.join(__dirname, '..', 'tests', 'date-group.js'));

var passed = 0;
var failed = 0;
var failures = [];

suites.forEach(function (suite) {
    console.log('\n' + suite.name);
    suite.tests.forEach(function (test) {
        try {
            test.fn();
            passed++;
            console.log('  ✓ ' + test.name);
        } catch (err) {
            failed++;
            failures.push({ suite: suite.name, test: test.name, err: err });
            console.log('  ✗ ' + test.name);
        }
    });
});

console.log('\n' + (passed + failed) + ' tests: ' + passed + ' passed, ' + failed + ' failed');
failures.forEach(function (f) {
    console.log('\nFAIL: ' + f.suite + ' > ' + f.test);
    console.log(f.err && f.err.stack ? f.err.stack : f.err);
});

process.exit(failed ? 1 : 0);
