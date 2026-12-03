/*!
 * Shared fixtures for the JsRender CSP bytecode regression.
 *
 * `registerResources` is deliberately self-contained (no closure references):
 * the same function source is evaluated inside the Node test process and inside
 * a vm sandbox loading the browser build (jsrender.js + csp/jsrender-csp.js),
 * so both entries exercise identical helpers, converters and custom tags and
 * record identical side-effect order into the supplied `events` array.
 */
'use strict';

function registerResources(jsr, events) {
	events = events || [];
	function rec(tag, value) { events.push(tag + ':' + value); }

	jsr.views.helpers({
		// Records every call so short-circuit / evaluation order is observable.
		sc: function (v) { rec('helper.sc', v); return v; },
		hUpper: function (s) { rec('helper.hUpper', s); return String(s).toUpperCase(); },
		hThrows: function () { rec('helper.hThrows'); throw new Error('HELPER_BOOM'); },
		util: {
			fmt: function (x) { rec('helper.util.fmt', x); return 'U(' + x + ')'; }
		}
	});

	jsr.views.converters({
		cUp: function (v) { rec('converter.cUp', v); return String(v).toUpperCase(); },
		cRec: function (v) { rec('converter.cRec', v); return '[' + v + ']'; }
	});

	jsr.views.tags({
		// Simple function custom tag: {{shout name/}}
		shout: function (name) {
			rec('tag.shout', name);
			return 'SHOUT(' + name + ')';
		},
		// Block custom tag with a render method; returns undefined so JsRender
		// renders its block content, exactly like the built-in flow tags.
		box: {
			flow: true,
			render: function () {
				var tc = this.tagCtx;
				rec('tag.box', 'i=' + tc.index + ' args=' + JSON.stringify(tc.args) +
					' props=' + Object.keys(tc.props).join(','));
				return undefined;
			}
		},
		// Records the parent view context (type/index/parent type) so #parent and
		// tag parent-view context parity is compared through the real View tree.
		parentTag: {
			flow: true,
			render: function () {
				var v = this.tagCtx.view;
				rec('tag.parentTag', 'type=' + v.type + ' index=' + v.index +
					' parent=' + (v.parent ? v.parent.type : 'none'));
				return 'P[' + (v.parent ? v.parent.type : 'none') + ']';
			}
		}
	});

	return events;
}

// Named partials bundled into the CSP artifact and registered as legacy named
// templates for the old-entry comparison.
var PARTIALS = {
	pgreet: '<i>{{>name}}</i>',
	plist: '{{for items}}[{{:#index}}]{{:name}}{{/for}}',
	pdeep: 'deep:{{include tmpl="plist"/}}'
};

// The shared supported template group. Every markup is inside the declared CSP
// expression/tag scope and must produce identical output and event order on the
// legacy entry and the CSP bytecode entry.
var CASES = [
	{
		name: 'c01_escape',
		markup: 'A={{>a}}|B={{:b}}|C={{>c}}',
		data: { a: '<x>&"\'', b: '<raw>', c: 'a&b' }
	},
	{
		name: 'c02_literals_ops',
		markup: '{{:n}}/{{:t}}/{{:f}}/{{:z}}/{{:num}} | {{:a+b*2}} {{:(a+b)*c}} {{:a>b && c}} {{:a||d}} {{:!f}} {{:a===1}} {{:a ? "Y" : "N"}}',
		data: { n: null, t: true, f: false, z: 'str', num: 42, a: 1, b: 2, c: 3, d: 0 }
	},
	{
		name: 'c03_short_circuit',
		markup: '{{:~sc("a") && ~sc("b")}}/{{:~sc("x") || ~sc("y")}}/{{:~sc(0) && ~sc("z")}}',
		data: {}
	},
	{
		name: 'c04_if_chain',
		markup: '{{if score > 90}}A{{else score > 60}}B{{else}}C{{/if}}',
		data: { score: 70 }
	},
	{
		name: 'c05_if_escape',
		markup: '{{if name}}Hi {{>name}}{{else}}nobody{{/if}}',
		data: { name: '<Bo>' }
	},
	{
		name: 'c06_for_basic',
		markup: '<ul>{{for items}}<li>{{:#index}}-{{>name}}</li>{{/for}}</ul>',
		data: { items: [{ name: 'A' }, { name: 'B' }] }
	},
	{
		name: 'c07_for_empty_else',
		markup: '{{for items}}ITEM {{:name}}{{else}}EMPTY{{/for}}',
		data: { items: [] }
	},
	{
		name: 'c08_for_nested_index',
		markup: '{{for outer}}O{{:#index}}:{{for inner}}I{{:#index}}={{:v}} {{/for}};{{/for}}',
		data: { outer: [{ inner: [{ v: 1 }, { v: 2 }] }, { inner: [{ v: 3 }] }] }
	},
	{
		name: 'c09_include_named',
		markup: 'Start {{include tmpl="pgreet"/}} End',
		data: { name: 'Jim' }
	},
	{
		name: 'c10_include_block_context',
		markup: '{{include addr}}Street={{:street}} City={{:city}}{{/include}}',
		data: { addr: { street: 'Main St', city: 'NYC' } }
	},
	{
		name: 'c11_include_partial_for',
		markup: 'List:{{include tmpl="plist"/}}',
		data: { items: [{ name: 'x' }, { name: 'y' }] }
	},
	{
		name: 'c12_include_deep_nested',
		markup: 'D={{include tmpl="pdeep"/}}',
		data: { items: [{ name: 'z' }] }
	},
	{
		name: 'c13_converter_order',
		markup: '{{cUp:name}}/{{cRec:label}}/{{cUp:~sc(name)}}',
		data: { name: 'abc', label: 'L' }
	},
	{
		name: 'c14_custom_func_tag',
		markup: '{{shout name/}}!',
		data: { name: 'Sam' }
	},
	{
		name: 'c15_custom_block_tag',
		markup: '{{box title=~sc(name)}}Body:{{>name}}{{/box}}',
		data: { name: '<Q>' }
	},
	{
		name: 'c16_custom_parent_context',
		markup: '{{for items}}{{parentTag/}}|{{/for}}',
		data: { items: [{ name: 'a' }, { name: 'b' }] }
	},
	{
		name: 'c17_helper_dotted',
		markup: '{{:~util.fmt(name)}}',
		data: { name: 'X' }
	},
	{
		name: 'c18_helper_args_order',
		markup: '{{:~sc("p")}}-{{:~sc(name)}}',
		data: { name: 'N' }
	},
	{
		name: 'c19_bracket_paths',
		markup: '{{:obj["k"]}}/{{:arr[1]}}/{{:obj[k]}}',
		data: { obj: { k: 'KV' }, arr: ['a', 'b'], k: 'k' }
	},
	{
		name: 'c20_mixed_composition',
		markup: 'Hello {{:name}}! <b>{{>html}}</b> {{if ok}}[OK]{{/if}} {{for xs}}{{:v}}{{/for}}',
		data: { name: 'Bob', html: '<i>', ok: true, xs: [{ v: 1 }, { v: 2 }] }
	},
	{
		name: 'c21_context_helper',
		markup: '{{:~ctxWow(x)}}',
		data: { x: 7 },
		// Function-valued render context: Node entry only (cannot cross JSON/vm
		// serialization); the browser matrix covers global helpers instead.
		context: {
			ctxWow: function (v) { if (currentEvents) { currentEvents.push('ctxWow:' + v); } return 'W' + v; }
		}
	},
	{
		// Helper + #parent inside a for body forces the child (and via legacy
		// propagation the root) onto the full View path.
		name: 'c22_for_body_helper_parent',
		markup: '{{for items}}{{:~sc(name)}}/{{:#parent.k}};{{/for}}',
		data: { k: 'K', items: [{ name: 'a' }, { name: 'b' }] }
	},
	{
		// Non-flow function custom tag nested inside for: the body program's
		// tag-flow rule forces View infrastructure and propagates to the root.
		name: 'c23_for_body_func_tag',
		markup: '{{for items}}{{shout name/}};{{/for}}',
		data: { items: [{ name: 'a' }, { name: 'b' }] }
	}
];

// The runner binds the active comparison log here so the per-render context
// helper (c21) records side effects into the same ordered event stream.
var currentEvents = null;
function bindContextEvents(arr) { currentEvents = arr; }
function unbindContextEvents() { currentEvents = null; }

// Templates that must fail at RENDER time on both entries with the same
// attribution (JsRender registry/runtime errors, not CSP compile errors).
var RUNTIME_ERROR_CASES = [
	{ name: 'e_unknown_tag', markup: '{{noSuchTag x/}}', data: {}, match: /Unknown tag/ },
	{ name: 'e_unknown_converter', markup: '{{noSuchCvt:x}}', data: {}, match: /Unknown converter/ },
	{ name: 'e_helper_throw', markup: '{{:~hThrows()}}', data: {}, match: /HELPER_BOOM/ },
	{ name: 'e_unknown_helper', markup: '{{:~missingHelper(1)}}', data: {}, match: /is not a function|not registered/ }
];

// Unsupported grammar: the OFFLINE precompile entry must reject these with a
// template-position error instead of emitting a bytecode artifact.
var OFFLINE_REJECT = [
	{ name: 'r_data_method_call', markup: '{{:data.foo()}}', reason: /calls are only allowed|function calls/i },
	{ name: 'r_bare_method_call', markup: '{{:obj.foo()}}', reason: /calls are only allowed|function calls/i },
	{ name: 'r_assignment', markup: '{{:a = b}}', reason: /unexpected token|outside the CSP expression scope/i },
	{ name: 'r_new', markup: '{{:new Foo()}}', reason: /unexpected|calls are only allowed/i },
	{ name: 'r_eval', markup: '{{:eval("x")}}', reason: /calls are only allowed|function calls/i },
	{ name: 'r_function_ctor', markup: '{{:Function("x")}}', reason: /calls are only allowed|function calls/i },
	{ name: 'r_code_tag', markup: '{{*console.log(1)}}', reason: /code tags/i },
	{ name: 'r_optional_chaining', markup: '{{:a?.b}}', reason: /unexpected character|unexpected token/i },
	{ name: 'r_mismatched_close', markup: '{{if a}}x{{/if}}{{/for}}', reason: /without|unmatched|mismatch/i },
	{ name: 'r_unclosed_block', markup: '{{for items}}{{:name}}', reason: /unmatched|missing/i },
	{ name: 'r_bad_expression', markup: '{{:a + }}', reason: /expected|unexpected end/i },
	{ name: 'r_constructor_segment', markup: '{{:~util.constructor}}', reason: /forbidden[\s\S]*segment/i }
];

// Small locked-down scenario used by the Function/eval lockdown proofs
// (Node child process + browser vm sandbox).
var LOCK_SCENARIO = {
	name: 'lock_main',
	markup: 'LOCK {{:~sc("go")}} {{for items}}[{{:#index}}]{{shout name/}}{{/for}} ' +
		'{{if ok}}{{include tmpl="lock_part"/}}{{else}}NO{{/if}}',
	data: { ok: true, items: [{ name: 'a' }, { name: 'b' }] },
	partials: { lock_part: '<i>{{>label}}</i>' },
	partialData: { label: 'P' }
};

module.exports = {
	registerResources: registerResources,
	PARTIALS: PARTIALS,
	CASES: CASES,
	RUNTIME_ERROR_CASES: RUNTIME_ERROR_CASES,
	OFFLINE_REJECT: OFFLINE_REJECT,
	LOCK_SCENARIO: LOCK_SCENARIO,
	bindContextEvents: bindContextEvents,
	unbindContextEvents: unbindContextEvents
};
