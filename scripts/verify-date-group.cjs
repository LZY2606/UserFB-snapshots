/*
 * End-to-end verification for the Pikaday date-group feature.
 *
 * Boots a jsdom window, loads the real pikaday.js + pikaday-group.js and runs
 * the shared scenario suite (tests/date-group-scenarios.js) which is also used
 * by examples/date-group.html. Also runs the pure mocha-style suite via the
 * lightweight shim runner logic by spawning it separately is unnecessary: the
 * scenario suite covers DOM integration; run `node scripts/run-date-group-tests.cjs`
 * for the solver/coordinator unit checks (4000-case brute force included).
 *
 * Usage: node scripts/verify-date-group.cjs
 */
'use strict';

var path = require('path');
var fs = require('fs');

var repoRoot = path.join(__dirname, '..');
var jsdom = require('./_jsdom.cjs');
var JSDOM = jsdom.JSDOM;

var dom = new JSDOM(
    '<!doctype html><html><head><meta charset="utf-8"></head><body></body></html>',
    { url: 'https://date-group.example.test/', pretendToBeVisual: true }
);

var window = dom.window;
var document = window.document;

// Expose the browser globals Pikaday's UMD/factory expects at load time.
var globalsToCopy = [
    'window', 'document', 'navigator', 'Element', 'HTMLElement', 'HTMLInputElement',
    'HTMLSelectElement', 'HTMLTextAreaElement', 'Node', 'Event', 'CustomEvent',
    'MouseEvent', 'KeyboardEvent', 'MutationObserver', 'getComputedStyle',
    'requestAnimationFrame', 'cancelAnimationFrame', 'ShadowRoot', 'NodeList',
    'HTMLCollection', 'SVGElement', 'DOMParser', 'addEventListener', 'removeEventListener',
    'KeyboardEvent', 'MouseEvent'
];
globalsToCopy.forEach(function (key) {
    if (dom.window[key] !== undefined) {
        var value = dom.window[key];
        if (typeof value === 'function' &&
            ['getComputedStyle', 'requestAnimationFrame', 'cancelAnimationFrame',
                'addEventListener', 'removeEventListener'].indexOf(key) !== -1) {
            value = value.bind(dom.window);
        }
        Object.defineProperty(globalThis, key, {
            value: value, configurable: true, writable: true
        });
    }
});
global.window = window;
global.document = document;
global.ResizeObserver = function () {
    this.observe = function () {};
    this.unobserve = function () {};
    this.disconnect = function () {};
};
if (!window.matchMedia) {
    window.matchMedia = function () {
        return { matches: false, addListener: function () {}, removeListener: function () {},
            addEventListener: function () {}, removeEventListener: function () {} };
    };
}
window.scrollTo = function () {};

// Load the real modules through CommonJS (their UMD branches run in this
// global-window environment exactly like the bundled smoke harness).
var Pikaday = require(path.join(repoRoot, 'pikaday.js'));
var DateGroup = require(path.join(repoRoot, 'pikaday-group.js'));
var Scenarios = require(path.join(repoRoot, 'tests', 'date-group-scenarios.js'));

if (typeof Pikaday !== 'function') {
    console.error('Pikaday did not export a constructor');
    process.exit(2);
}
if (typeof DateGroup !== 'function') {
    console.error('PikadayDateGroup did not export a constructor');
    process.exit(2);
}

var report = Scenarios.runScenarios({
    Pikaday: Pikaday,
    DateGroup: DateGroup,
    document: document,
    window: window
});

var failures = 0;
report.results.forEach(function (scenario) {
    console.log('\n=== ' + scenario.name + ' [' + (scenario.ok ? 'PASS' : 'FAIL') + '] ===');
    scenario.checks.forEach(function (check) {
        if (check.ok) {
            console.log('  ✓ ' + check.name);
        } else {
            failures++;
            console.log('  ✗ ' + check.name + (check.detail ? ' :: ' + check.detail : ''));
        }
    });
    if (scenario.error) {
        failures++;
        console.log('  ERROR: ' + scenario.error);
    }
});

console.log('\n------------------------------------------------------------');
console.log('Scenarios: ' + report.scenarioCount +
    ' | checks: ' + report.checkCount +
    ' | failed checks: ' + report.failedChecks);
console.log('OVERALL: ' + (report.allPassed ? 'ALL PASSED' : 'FAILURES'));

// Persist a machine-readable report for evidence/tooling.
var evidenceDir = process.env.DG_EVIDENCE_DIR || path.join(repoRoot, 'runtime-evidence');
try {
    if (!fs.existsSync(evidenceDir)) {
        fs.mkdirSync(evidenceDir, { recursive: true });
    }
    fs.writeFileSync(path.join(evidenceDir, 'date-group-jsdom-report.json'),
        JSON.stringify(report, null, 2));
    console.log('Report written to ' + path.join(evidenceDir, 'date-group-jsdom-report.json'));
} catch (e) {
    console.log('(could not write evidence report: ' + e.message + ')');
}

try { dom.window.close(); } catch (e) { /* noop */ }
process.exit(report.allPassed ? 0 : 1);
