/*!
 * Standalone proof harness invoked by task_support/feature.test.cjs.
 *
 * It replaces the global Function constructor and eval with functions that
 * throw immediately (and count calls) BEFORE loading the CSP runtime entry,
 * then renders a JSON-restored versioned artifact covering nested for,
 * include, a custom tag, a converter, helpers and short-circuit logic.
 *
 * A successful run prints CSP_NO_CODEGEN_PROOF_OK and exits 0; any dynamic
 * code-generation attempt makes the render throw CSP_DENY_* and fails the
 * process.
 */

'use strict';

var assert = require('node:assert/strict');
var path = require('node:path');
var ROOT = path.resolve(__dirname, '..');

var calls = { Function: 0, eval: 0 };
function deny(name) {
	return function denied() {
		calls[name]++;
		throw new Error('CSP_DENY_' + name + '_CALLED');
	};
}
global.Function = deny('Function');
global.eval = deny('eval');

// Load the CSP Node entry only AFTER the globals are blocked.
var csp = require(path.join(ROOT, 'csp', 'index.cjs'));
var jsr = csp.jsrender;

var events = [];
jsr.views.helpers({
	side: function (tag, v) { events.push('side:' + tag); return v; },
	shout: function (x) { return 'U(' + x + ')'; }
});
jsr.views.converters({ up: function (v) { return String(v).toUpperCase(); } });
jsr.views.tags({
	fullName: function (p) { return p.first + ' ' + p.last; },
	spy: function () {
		var v = this.tagCtx.view;
		events.push('spy:' + v.type);
		return 'S';
	}
});

var bundle = {
	partial: "<i>{{up:title}}</i>",
	main: [
		'Outer {{>safe}}|',
		'{{if ready && ~side("if", 1)}}YES{{else ~side("else", 0)}}NO{{/if}}|',
		'{{for people}}[{{:#index}}{{:name}}{{spy/}}]{{/for}}|',
		'{{include partialData tmpl="partial"/}}|',
		'{{fullName person/}}|',
		'{{:~shout(name)}}'
	].join('')
};

var artifact = csp.precompileBundle(bundle);
// Simulate shipping the artifact as JSON and restoring it on the page side.
var restored = JSON.parse(JSON.stringify(artifact));
assert.equal(restored.f, 'jsr-csp');
assert.equal(restored.v, csp.version);

var out = csp.render(restored, {
	safe: '<b>&',
	ready: true,
	people: [{ name: 'A' }, { name: 'B' }],
	partialData: { title: 'hi' },
	person: { first: 'Jo', last: 'Doe' },
	name: 'X'
}, undefined, { name: 'main' });

console.log('PROOF_OUTPUT=' + out);
console.log('PROOF_EVENTS=' + events.join(','));

assert.ok(out.indexOf('Outer &lt;b&gt;&amp;|') === 0, 'escaped output: ' + out);
assert.ok(out.indexOf('YES') >= 0, 'if/short-circuit branch');
assert.ok(out.indexOf('[0AS]') >= 0 && out.indexOf('[1BS]') >= 0, 'nested for + custom tag: ' + out);
assert.ok(events.join(',') === 'side:if,side:else,spy:item,spy:item', 'side-effect order/context: ' + events.join(','));
assert.ok(out.indexOf('<i>HI</i>') >= 0, 'include + converter');
assert.ok(out.indexOf('Jo Doe') >= 0, 'custom tag with arg');
assert.ok(out.indexOf('U(X)') >= 0, 'registered helper call');
assert.deepEqual(calls, { Function: 0, eval: 0 }, 'blocked intrinsics were invoked');

console.log('CSP_NO_CODEGEN_PROOF_OK');
