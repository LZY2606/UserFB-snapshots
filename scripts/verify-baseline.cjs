/*
 * Baseline regression check for pikaday.js after the group integration:
 * instances NOT joined to a group must keep the original behaviour
 * (constructor default date, public setDate, field sync, onSelect,
 * preventOnSelect, adjustDate civil days, destroy).
 *
 * Usage: node scripts/verify-baseline.cjs
 */
'use strict';

var path = require('path');
var repoRoot = path.join(__dirname, '..');
var jsdom = require('./_jsdom.cjs');
var JSDOM = jsdom.JSDOM;

var dom = new JSDOM(
    '<!doctype html><html><body><input id="input"><input id="typed"></body></html>',
    { url: 'https://baseline.example.test/', pretendToBeVisual: true }
);
var window = dom.window;
var document = window.document;

['window', 'document', 'navigator', 'Element', 'HTMLElement', 'HTMLInputElement', 'Node',
    'Event', 'CustomEvent', 'MouseEvent', 'getComputedStyle', 'requestAnimationFrame',
    'cancelAnimationFrame'].forEach(function (key) {
    if (window[key] !== undefined) {
        Object.defineProperty(globalThis, key, { value: window[key], configurable: true, writable: true });
    }
});
global.window = window;
global.document = document;
window.scrollTo = function () {};

var assert = require('assert');
var Pikaday = require(path.join(repoRoot, 'pikaday.js'));
var DateGroup = require(path.join(repoRoot, 'pikaday-group.js'));

var checks = 0;
function check(name, fn) {
    fn();
    checks++;
    console.log('  ✓ ' + name);
}

try {
    check('ungrouped Pikaday still exports a constructor', function () {
        assert.strictEqual(typeof Pikaday, 'function');
    });

    check('runtime smoke scenario: setDate(2026-02-28) sticks', function () {
        var input = document.getElementById('input');
        var calls = [];
        var v = new Pikaday({ field: input, onSelect: function (d) { calls.push(d); } });
        v.setDate(new Date(2026, 1, 28));
        assert.strictEqual(v.getDate().getDate(), 28);
        assert.strictEqual(v.getDate().getMonth(), 1);
        assert.strictEqual(input.value, v.toString());
        assert.strictEqual(calls.length, 1);
        assert.strictEqual(calls[0].getDate(), 28);
        v.destroy();
    });

    check('preventOnSelect suppresses the callback', function () {
        var input = document.createElement('input');
        document.body.appendChild(input);
        var calls = 0;
        var v = new Pikaday({ field: input, onSelect: function () { calls++; } });
        v.setDate(new Date(2024, 0, 10), true);
        assert.strictEqual(calls, 0);
        assert.strictEqual(v.getDate().getDate(), 10);
        v.destroy();
    });

    check('adjustDate advances by civil days across the leap day', function () {
        var v = new Pikaday();
        v.setDate(new Date(2024, 1, 28), true); // 2024-02-28
        v.adjustDate('add', 1);
        assert.strictEqual(v.toString(), 'Thu Feb 29 2024'); // default toDateString format
        v.adjustDate('add', 1);
        assert.strictEqual(v.getDate().getMonth(), 2);
        assert.strictEqual(v.getDate().getDate(), 1);
        v.destroy();
    });

    check('typed input change routes through setDate for ungrouped picker', function () {
        var input = document.getElementById('typed');
        var v = new Pikaday({ field: input, format: 'YYYY-MM-DD',
            toString: function (d) { return DateGroup.formatISO(d); },
            parse: function (s) { return DateGroup.parseISO(s); } });
        input.value = '2024-03-15';
        input.dispatchEvent(new window.Event('change', { bubbles: true }));
        assert.strictEqual(v.getDate().getFullYear(), 2024);
        assert.strictEqual(v.getDate().getMonth(), 2);
        assert.strictEqual(v.getDate().getDate(), 15);
        v.destroy();
    });

    check('group module does not alter ungrouped instances', function () {
        var input = document.createElement('input');
        document.body.appendChild(input);
        var v = new Pikaday({ field: input });
        assert.strictEqual(v._dateGroup, undefined);
        v.setDate(new Date(2025, 0, 1));
        assert.strictEqual(v.getDate().getFullYear(), 2025);
        v.destroy();
    });

    console.log('\nBASELINE: ' + checks + ' checks passed');
    dom.window.close();
    process.exit(0);
} catch (e) {
    console.error('BASELINE FAILURE:', e && e.stack ? e.stack : e);
    try { dom.window.close(); } catch (e2) { /* noop */ }
    process.exit(1);
}
