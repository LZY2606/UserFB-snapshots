/*!
 * Centralized regression for the JsRender CSP precompile + runtime entry.
 *
 * Run:  node task_support/feature.test.cjs
 *
 * Coverage:
 *  1. Node CSP entry API and versioned JSON artifact round-trip.
 *  2. Same supported template set through the legacy Function-based entry and
 *     the CSP bytecode entry: identical output and helper/tag side-effect order
 *     (values/escaping, if/else, nested for + #index/#parent, include,
 *     converters, custom tags, helper calls, logical short-circuit).
 *  3. Offline compiler rejects out-of-scope syntax with template positions.
 *  4. Runtime error attribution parity (unknown tag, throwing helper, bad path).
 *  5. Artifact loading validates version/opcodes/operands; forged instructions
 *     cannot reach arbitrary object functions or bypass registries.
 *  6. Function/eval replaced by throwing functions before loading the CSP entry
 *     (child process proof) + static source scan.
 *  7. Offline CLI produces a usable artifact.
 *  8. Browser entry (jsrender.js + csp/jsrender-csp.js in a VM) exports the same
 *     capability surface and matches the legacy browser entry; plus a
 *     Function/eval-blocked browser proof.
 */

'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const vm = require('node:vm');
const { spawnSync } = require('node:child_process');

const REPO = path.resolve(__dirname, '..');
const CSP_ENTRY = path.join(REPO, 'csp', 'index.cjs');
const CSP_CORE = path.join(REPO, 'csp', 'jsrender-csp.js');
const CSP_CLI = path.join(REPO, 'csp', 'precompile.cjs');
const NODE_ENTRY = path.join(REPO, 'jsrender-node.js');
const BROWSER_ENTRY = path.join(REPO, 'jsrender.js');
const PROOF_CHILD = path.join(__dirname, 'csp-proof-child.cjs');

// The Node CSP entry (bound to the Node JsRender runtime).
const csp = require(CSP_ENTRY);
const core = csp.core;

//----------------------------------------------------------
// Minimal test harness
//----------------------------------------------------------

let passed = 0;
let failed = 0;
const failures = [];

function test(name, fn) {
	try {
		fn();
		passed++;
		console.log('  ok - ' + name);
	} catch (e) {
		failed++;
		failures.push({ name: name, error: e });
		console.log('  FAIL - ' + name);
		console.log('    ' + String(e && e.message || e).split('\n').slice(0, 6).join('\n    '));
	}
}

async function main() {
	console.log('\n== 1. Node entry / artifact shape ==');

	test('CSP Node entry exports the same capability surface as the core', () => {
		['precompile', 'precompileBundle', 'compileBundle', 'compileProgram',
			'compileMarkup', 'validateArtifact', 'load', 'render', 'renderJson', 'createCsp']
			.forEach((k) => assert.equal(typeof csp[k], 'function', 'missing api.' + k));
		assert.equal(csp.format, 'jsr-csp');
		assert.equal(csp.version, 1);
		assert.equal(csp.jsrender && csp.jsrender.csp, csp);
		assert.equal(require(NODE_ENTRY).csp, csp);
	});

	test('precompile emits a versioned, JSON-round-trippable artifact', () => {
		const art = csp.precompile('Hello {{>name}} {{:n}}', { name: 'shape' });
		assert.equal(art.f, 'jsr-csp');
		assert.equal(art.v, 1);
		assert.ok(art.t.shape);
		assert.equal(art.t.shape.n, 'shape');
		const json = JSON.stringify(art);
		const restored = JSON.parse(json);
		assert.deepEqual(restored, art);
		// No functions / undefined / symbols survive the JSON round trip.
		assert.doesNotMatch(json, /"fn"|function\s*\(/);
		const out = csp.render(restored, { name: '<Q>', n: 3 });
		assert.equal(out, 'Hello &lt;Q&gt; 3');
	});

	test('precompileBundle accepts name->markup maps and arrays', () => {
		const a = csp.precompileBundle({ a: '{{:x}}', b: '{{:y}}' });
		assert.deepEqual(Object.keys(a.t).sort(), ['a', 'b']);
		const b = csp.precompileBundle([{ name: 'c', markup: '{{:z}}' }]);
		assert.ok(b.t.c);
	});

	//----------------------------------------------------------
	// Shared resources + isolated JsRender instances for parity
	//----------------------------------------------------------

	function freshJsr() {
		for (const key of Object.keys(require.cache)) {
			if (key === NODE_ENTRY || key.endsWith(path.sep + 'jsrender-node.js')) {
				delete require.cache[key];
			}
		}
		return require(NODE_ENTRY);
	}

	function registerResources(jsr, events) {
		jsr.views.helpers({
			// Side-effect recorder with an explicit tag label and return value.
			side: function (tag, v) { events.push('side:' + tag); return v; },
			// Records the View this-context (type) of helper invocation.
			record: function (x) { events.push('record:' + x + '@' + (this && this.type)); return x; },
			boom: function () { throw new Error('HELPER_BOOM_XYZ'); },
			util: {
				method: function (x) { events.push('utilMethod:' + x); return 'UM(' + x + ')'; },
				val: 42
			},
			limits: { minVal: 2, maxVal: 10 }
		});
		jsr.views.converters({
			up: function (v) { return String(v).toUpperCase(); },
			wrap: function (v) { return '[' + v + ']'; }
		});
		jsr.views.tags({
			// Simple function tag (README style).
			fullName: function (person) { return person.first + ' ' + person.last; },
			// Records tagCtx.view hierarchy for parent-context parity.
			parentSpy: function () {
				const v = this.tagCtx.view;
				events.push('spy:' + v.type + '/' + (v.parent ? v.parent.type : '-'));
				return 'P';
			},
			// Flow block tag whose render returns undefined -> block content renders.
			wrapTag: {
				contentCtx: true,
				render: function () { events.push('wrapTag:' + this.tagCtx.args[0]); }
			},
			// Tag that throws, for error-attribution parity.
			boomTag: function () { throw new Error('TAG_BOOM_XYZ'); }
		});
	}

	// Same supported template set exercised against both entries.
	const CASES = [
		{
			id: 'plain-value-and-escaping',
			markup: 'Hi {{:name}} ! {{>name}}',
			data: { name: '<A>&"Q' }
		},
		{
			id: 'converter-and-html',
			markup: '{{up:name}} | {{wrap:name}} | {{>name}} | {{:name}}',
			data: { name: '<x>' }
		},
		{
			id: 'literals-arithmetic-precedence',
			markup: '{{:"hello world" + "!" + 1.5 + true + null}} {{:1 + 2 * 3}} {{:(1 + 2) * 3}} {{:10 % 3}} {{:(price * 100 - discount) / rate}}',
			data: { price: 10, discount: 2, rate: 2 }
		},
		{
			id: 'comparisons',
			markup: '{{:x >= 3 ? "big" : "small"}} {{:x === 3}} {{:x != 4}} {{:a < b}}',
			data: { x: 3, a: 1, b: 2 }
		},
		{
			id: 'short-circuit-order-and-values',
			markup: '{{:~side("a", 1) && ~side("b", 0) || ~side("c", 1) ? ~side("then", 1) : ~side("else", 1)}}',
			data: {}
		},
		{
			id: 'short-circuit-or-and',
			markup: '{{:~side("a", 0) || ~side("b", 1) && ~side("c", 0)}}',
			data: {}
		},
		{
			id: 'short-circuit-in-if',
			markup: '{{if ready && ~side("cond", 1)}}YES{{else}}NO{{/if}}',
			data: { ready: true }
		},
		{
			id: 'if-else-chain-first',
			markup: '{{if ~side("if1", x)}}Y{{else ~side("e1", y)}}N1{{else ~side("e2", z)}}N2{{else}}Z{{/if}}',
			data: { x: 5, y: 7, z: 9 }
		},
		{
			id: 'if-else-chain-second',
			markup: '{{if ~side("if1", x)}}Y{{else ~side("e1", y)}}N1{{else ~side("e2", z)}}N2{{else}}Z{{/if}}',
			data: { x: 0, y: 7, z: 9 }
		},
		{
			id: 'if-else-chain-final',
			markup: '{{if x}}Y{{else y}}N1{{else z}}N2{{else}}Z{{/if}}',
			data: { x: 0, y: 0, z: 9 }
		},
		{
			id: 'if-falsy-plain',
			markup: 'A{{if nickname}}nick={{:nickname}}{{/if}}B',
			data: { nickname: '' }
		},
		{
			id: 'ternary-path',
			markup: '{{:person.nickname ? "Nickname: " + person.nickname : "(no nickname)"}}',
			data: { person: { nickname: 'Jim' } }
		},
		{
			id: 'ternary-path-empty',
			markup: '{{:person.nickname ? "Nickname: " + person.nickname : "(no nickname)"}}',
			data: { person: {} }
		},
		{
			id: 'for-basic-index-escape',
			markup: '<ul>{{for people}}<li>{{:#index}}:{{:name}}/{{>name}}</li>{{/for}}</ul>',
			data: { people: [{ name: 'A<' }, { name: 'B>&' }] }
		},
		{
			id: 'for-nested-index-restore',
			markup: '{{for groups}}G{{:#index}}[{{for items}}-{{:#index}}:{{:name}}{{/for}}];{{/for}}',
			data: { groups: [{ items: [{ name: 'a' }, { name: 'b' }] }, { items: [{ name: 'c' }] }] }
		},
		{
			id: 'for-parent-view-type',
			markup: '{{for people}}{{:#index}}/{{:name}}/parent={{:#parent.type}}{{/for}}',
			data: { people: [{ name: 'A' }, { name: 'B' }] }
		},
		{
			id: 'for-range-props',
			markup: '{{for start=0 end=3 step=1}}{{:#index}},{{/for}}',
			data: {}
		},
		{
			id: 'for-reverse-prop',
			markup: '{{for items reverse=true}}{{:name}}{{/for}}',
			data: { items: [{ name: 'A' }, { name: 'B' }, { name: 'C' }] }
		},
		{
			id: 'helper-this-top',
			markup: '{{:~record(name)}}',
			data: { name: 'Bob' }
		},
		{
			id: 'helper-this-in-for',
			markup: '{{for items}}{{:~record(name)}}{{/for}}',
			data: { items: [{ name: 'A' }, { name: 'B' }] }
		},
		{
			id: 'helper-object-method',
			markup: '{{:~util.method(name)}}/{{:~util.val}}',
			data: { name: 'X' }
		},
		{
			id: 'helper-comparison-context',
			markup: '{{if ~limits.maxVal > (product.price * 100 - discount) / rate}}HIGH{{else}}LOW{{/if}}',
			data: { product: { price: 10 }, discount: 2, rate: 2 }
		},
		{
			id: 'custom-function-tag',
			markup: '{{fullName person/}}',
			data: { person: { first: 'Jim', last: 'Black' } }
		},
		{
			id: 'custom-tag-view-context',
			markup: '{{for items}}{{parentSpy/}}{{/for}}',
			data: { items: [1, 2] }
		},
		{
			id: 'custom-block-tag-content',
			markup: '{{wrapTag title}}Body={{:text}}{{/wrapTag}}',
			data: { title: 'T', text: 'Hi' }
		},
		{
			id: 'include-block-data-context',
			markup: '{{include address}}Street={{:street}}<{{>street}}>{{/include}}',
			data: { address: { street: 'Main St' } }
		},
		{
			id: 'null-missing-output',
			markup: '[{{:missing}}][{{:maybeNull}}][{{:maybeUndef}}]',
			data: { maybeNull: null }
		}
	];

	const BUNDLE_CASES = [
		{
			id: 'include-named-partial',
			entry: 'addressTmpl',
			data: { name: 'Jim', address: { street: 'Main' } },
			bundle: {
				streetTmpl: '<i>{{:street}}</i>',
				addressTmpl: "{{:name}}'s address is {{include address tmpl='streetTmpl'/}}."
			}
		},
		{
			id: 'include-bundle-converter-custom',
			entry: 'main',
			data: { d: { title: 'hi' }, people: [{ name: 'A' }, { name: 'B' }], person: { first: 'Jo', last: 'Doe' } },
			bundle: {
				partial: '<i>{{up:title}}</i>',
				main: '{{for people}}{{parentSpy/}}{{/for}}{{include d tmpl="partial"/}}{{fullName person/}}'
			}
		}
	];

	console.log('\n== 2. Old entry vs CSP entry parity (output + side-effect order) ==');

	function runOld(caseDef, jsr, events) {
		if (caseDef.bundle) {
			jsr.templates(caseDef.bundle);
			return jsr.templates[caseDef.entry].render(caseDef.data, caseDef.context);
		}
		return jsr.templates(caseDef.markup).render(caseDef.data, caseDef.context);
	}

	function runNew(caseDef, jsr, events) {
		const api = core.createCsp(jsr);
		if (caseDef.bundle) {
			const art = api.precompileBundle(caseDef.bundle);
			const bundle = api.load(JSON.parse(JSON.stringify(art)));
			return bundle.render(caseDef.entry, caseDef.data, caseDef.context);
		}
		const art = api.precompile(caseDef.markup, { name: caseDef.id });
		return api.render(JSON.parse(JSON.stringify(art)), caseDef.data, caseDef.context);
	}

	for (const c of CASES.concat(BUNDLE_CASES)) {
		test('parity: ' + c.id, () => {
			const evOld = [], evNew = [];
			const jsrOld = freshJsr();
			const jsrNew = freshJsr();
			registerResources(jsrOld, evOld);
			registerResources(jsrNew, evNew);
			const oldOut = runOld(c, jsrOld, evOld);
			const newOut = runNew(c, jsrNew, evNew);
			assert.equal(newOut, oldOut, 'output mismatch');
			assert.deepEqual(evNew, evOld, 'side-effect order mismatch\nold: ' + evOld.join('|') + '\nnew: ' + evNew.join('|'));
			// Sanity: the case actually exercised something.
			assert.ok(typeof newOut === 'string');
		});
	}

	//----------------------------------------------------------
	// 3. Offline compiler position errors for out-of-scope syntax
	//----------------------------------------------------------

	console.log('\n== 3. Offline rejection with template positions ==');

	const BAD_TEMPLATES = [
		{ id: 'data-method-call', markup: '{{:name.toUpperCase()}}', code: 'EXPRESSION_SYNTAX' },
		{ id: 'assignment', markup: '{{:x = 1}}', code: 'EXPRESSION_SYNTAX' },
		{ id: 'new-constructor', markup: '{{:new Foo()}}', code: 'EXPRESSION_SYNTAX' },
		{ id: 'eval-call', markup: '{{:eval("x")}}', code: 'EXPRESSION_SYNTAX' },
		{ id: 'dynamic-bracket', markup: '{{:a[b]}}', code: 'EXPRESSION_SYNTAX' },
		{ id: 'unbalanced-paren', markup: '{{:(a + b}}', code: 'EXPRESSION_SYNTAX' },
		{ id: 'blocked-constructor-root', markup: '{{:constructor}}', code: 'UNSAFE_PATH' },
		{ id: 'blocked-constructor-segment', markup: '{{:a.constructor}}', code: 'UNSAFE_PATH' },
		{ id: 'unmatched-close', markup: 'a{{/if}}', code: 'UNMATCHED_CLOSE' },
		{ id: 'mismatched-close', markup: '{{if a}}x{{/for}}', code: 'BLOCK_MISMATCH' },
		{ id: 'unclosed-block', markup: '{{if a}}x', code: 'UNCLOSED_BLOCK' },
		{ id: 'else-if-form', markup: '{{if a}}1{{else if b}}2{{/if}}', code: 'ELSE_IF_UNSUPPORTED' },
		{ id: 'code-tag', markup: '{{* x = 1}}', code: 'UNSUPPORTED_CODE_TAG' },
		{ id: 'data-link-marker', markup: '{^{for items}}x{{/for}}', code: 'UNSUPPORTED_BIND' },
		{ id: 'stray-else', markup: '{{else}}', code: 'ELSE_WITHOUT_BLOCK' }
	];

	for (const b of BAD_TEMPLATES) {
		test('offline error: ' + b.id + ' (' + b.code + ')', () => {
			let err = null;
			try { core.compileProgram(b.markup, { name: 'bad-' + b.id }); } catch (e) { err = e; }
			assert.ok(err, 'expected compile error');
			assert.equal(err.name, 'JsRenderCspCompileError');
			assert.equal(err.code, b.code, 'error code: ' + err.code + ' / ' + err.message);
			assert.ok(Number.isInteger(err.line) && err.line >= 1, 'line present: ' + err.line);
			assert.ok(Number.isInteger(err.column) && err.column >= 1, 'column present: ' + err.column);
			assert.ok(Number.isInteger(err.offset) && err.offset >= 0, 'offset present: ' + err.offset);
			assert.equal(err.template, 'bad-' + b.id);
			// The reported position must point inside the offending template.
			assert.ok(err.offset < b.markup.length || b.id === 'unclosed-block');
		});
	}

	test('offline error message includes source location text', () => {
		try { core.compileProgram('xx {{:a.b.c()}}', { name: 'loc' }); assert.fail('should throw'); }
		catch (e) {
			assert.match(e.message, /line \d+, column \d+, offset \d+/);
			assert.equal(e.line, 1);
			assert.ok(e.column >= 6);
		}
	});

	//----------------------------------------------------------
	// 4. Runtime error attribution parity
	//----------------------------------------------------------

	console.log('\n== 4. Runtime error attribution parity ==');

	function pairedErrorCase(name, markup, data, registerExtra) {
		test('error parity: ' + name, () => {
			const evOld = [], evNew = [];
			const jsrOld = freshJsr();
			const jsrNew = freshJsr();
			registerResources(jsrOld, evOld);
			registerResources(jsrNew, evNew);
			if (registerExtra) { registerExtra(jsrOld); registerExtra(jsrNew); }
			const apiNew = core.createCsp(jsrNew);

			let oldErr = null, newErr = null;
			try { jsrOld.templates(markup).render(data || {}); } catch (e) { oldErr = e; }
			try { apiNew.render(apiNew.precompile(markup, { name: 'err-' + name }), data || {}); } catch (e) { newErr = e; }

			assert.ok(oldErr, 'old entry should throw');
			assert.ok(newErr, 'new entry should throw');
			assert.equal(newErr.name, oldErr.name, 'error constructor/type matches');
			return { oldErr, newErr };
		});
	}

	pairedErrorCase('unknown-tag', '{{noSuchTagXYZ/}}', {});
	pairedErrorCase('throwing-helper', '{{:~boom()}}', {});
	pairedErrorCase('throwing-custom-tag', '{{boomTag/}}', {});
	pairedErrorCase('deep-path-undefined', '{{:a.b.c}}', {});
	pairedErrorCase('unknown-helper-call', '{{:~doesNotExist()}}', {});

	test('unknown tag error message is identical and registry-gated', () => {
		const jsr = freshJsr();
		const api = core.createCsp(jsr);
		try { api.render(api.precompile('{{ghostTag/}}', { name: 'g' }), {}); assert.fail(); }
		catch (e) {
			assert.equal(e.name, 'JsRender Error');
			assert.match(e.message, /Unknown tag: \{\{ghostTag\}\}/);
		}
	});

	test('throwing helper preserves the original error message', () => {
		const jsr = freshJsr();
		registerResources(jsr, []);
		const api = core.createCsp(jsr);
		try { api.render(api.precompile('{{:~boom()}}', { name: 'b' }), {}); assert.fail(); }
		catch (e) { assert.equal(e.message, 'HELPER_BOOM_XYZ'); }
	});

	//----------------------------------------------------------
	// 5. Artifact validation / tamper resistance
	//----------------------------------------------------------

	console.log('\n== 5. Artifact validation and forge resistance ==');

	function richArtifact() {
		return csp.precompileBundle({
			a: '{{if x}}{{:name}}{{else}}{{:~side("z",1)}}{{/if}} {{for items}}{{:#index}}{{:n}}{{/for}}'
		});
	}

	function cloneArt(art) { return JSON.parse(JSON.stringify(art)); }

	test('valid artifact loads and renders through api.load', () => {
		const art = richArtifact();
		const bundle = csp.load(art);
		assert.ok(bundle.templates.a);
		const out = bundle.render('a', { x: 1, name: 'N', items: [{ n: 1 }, { n: 2 }] });
		assert.match(out, /N/);
		assert.match(out, /0112/);
	});

	test('rejects wrong format magic', () => {
		const art = cloneArt(richArtifact()); art.f = 'evil';
		assert.throws(() => csp.validateArtifact(art), /format/);
	});

	test('rejects unsupported version', () => {
		const art = cloneArt(richArtifact()); art.v = 999;
		assert.throws(() => csp.load(art), /version/);
	});

	test('rejects unknown opcode', () => {
		const art = cloneArt(richArtifact());
		const code = art.t.a.b[0].br[0].a[0]; // if condition bytecode
		code.push(['EVIL_OPCODE', 1]);
		assert.throws(() => csp.load(art), /Unknown opcode/);
	});

	test('rejects out-of-range jump target', () => {
		const art = csp.precompile('{{:a && b}}', { name: 'j' });
		const code = art.t.j.b[0].br[0].a[0];
		const jump = code.find((ins) => ins[0] === 'jfalse');
		assert.ok(jump);
		jump[1] = 9999;
		assert.throws(() => csp.load(art), /Invalid jump target/);
	});

	test('rejects blocked path segments in operands', () => {
		const art = csp.precompile('{{:a.b}}', { name: 'p' });
		const code = art.t.p.b[0].br[0].a[0];
		const pathIns = code.find((ins) => ins[0] === 'dpath');
		pathIns[1] = ['constructor', 'constructor'];
		assert.throws(() => csp.load(art), /Invalid identifier operand/);
	});

	test('rejects blocked helper names in call operands', () => {
		const art = csp.precompile('{{:~foo()}}', { name: 'h' });
		const code = art.t.h.b[0].br[0].a[0];
		const call = code.find((ins) => ins[0] === 'hcall');
		call[1] = 'constructor';
		assert.throws(() => csp.load(art), /Invalid identifier operand/);
	});

	test('rejects non-primitive PUSH operands', () => {
		const art = csp.precompile('{{:x}}', { name: 'pu' });
		const code = art.t.pu.b[0].br[0].a[0];
		code.unshift(['push', { evil: true }]);
		assert.throws(() => csp.load(art), /PUSH operand/);
	});

	test('rejects non-whitelisted VGET key', () => {
		const art = csp.precompile('{{:#index}}', { name: 'vg' });
		const code = art.t.vg.b[0].br[0].a[0];
		const vget = code.find((ins) => ins[0] === 'vget');
		vget[1] = 'constructor';
		assert.throws(() => csp.load(art), /VGET key not whitelisted/);
	});

	test('forged registry call cannot invoke arbitrary functions', () => {
		// A syntactically valid artifact that names a helper which is not
		// registered: resolution stays inside the registry/view and fails.
		const art = csp.precompile('{{:~missingHelper()}}', { name: 'forge' });
		const restored = JSON.parse(JSON.stringify(art));
		const jsr = freshJsr();
		const api = core.createCsp(jsr);
		assert.throws(() => api.render(restored, {}), /not a registered function/);

		// There is no call-value opcode at all: injecting one is a validation
		// failure, so a forged instruction stream cannot call data methods.
		const evilBranch = {
			a: [[['callValue', 0]]],
			p: {}, c: {},
			pn: { a: ['x'], p: {}, c: {} },
			body: null, sc: true
		};
		const evilGroup = { x: 'g', g: 'v', tag: ':', cv: null, oe: null, br: [evilBranch] };
		const evilProgram = { n: 'evil', b: [evilGroup] };
		const evil = { f: 'jsr-csp', v: 1, t: { evil: evilProgram } };
		assert.throws(() => api.load(evil), /Unknown opcode/);
	});

	test('artifact cannot smuggle functions through JSON', () => {
		const art = richArtifact();
		const json = JSON.stringify(art);
		assert.ok(!json.includes('function'));
		const parsed = JSON.parse(json);
		assert.equal(typeof parsed, 'object');
	});

	//----------------------------------------------------------
	// 6. CSP no-codegen proof (child process) + static scan
	//----------------------------------------------------------

	console.log('\n== 6. No dynamic code generation proof ==');

	test('static scan: CSP sources contain no Function/eval/script injection', () => {
		const files = [CSP_CORE, CSP_ENTRY, path.join(REPO, 'csp', 'precompile.cjs')];
		for (const f of files) {
			const raw = fs.readFileSync(f, 'utf8');
			const code = raw
				.replace(/\/\*[\s\S]*?\*\//g, '')
				.replace(/\/\/[^\n]*/g, '');
			assert.ok(!/new\s+Function\b/.test(code), f + ' uses new Function');
			assert.ok(!/\beval\s*\(/.test(code), f + ' uses eval(');
			assert.ok(!/Function\s*\(\s*["'`]/.test(code), f + ' builds Function from string');
			assert.ok(!/createElement\(\s*["']script["']/.test(code), f + ' inserts scripts');
			assert.ok(!/import\s*\(/.test(code), f + ' uses dynamic import');
		}
	});

	test('child proof: Function+eval throw before loading CSP entry; artifact renders', () => {
		const res = spawnSync(process.execPath, [PROOF_CHILD], { encoding: 'utf8' });
		if (res.status !== 0) {
			console.log(res.stdout);
			console.log(res.stderr);
		}
		assert.equal(res.status, 0, 'proof child exited ' + res.status);
		assert.match(res.stdout, /CSP_NO_CODEGEN_PROOF_OK/);
		assert.match(res.stdout, /PROOF_OUTPUT=Outer &lt;b&gt;&amp;\|YES\|\[0AS\]\[1BS\]\|<i>HI<\/i>\|Jo Doe\|U\(X\)/);
		assert.match(res.stdout, /PROOF_EVENTS=side:if,side:else,spy:item,spy:item/);
		assert.ok(!/CSP_DENY/.test(res.stdout + res.stderr), 'blocked intrinsics were triggered');
	});

	test('provided baseline still passes (legacy path + CSP gap reproduction)', () => {
		const res = spawnSync(process.execPath, [path.join(__dirname, 'baseline.cjs')], { encoding: 'utf8' });
		assert.equal(res.status, 0, res.stderr || res.stdout);
		assert.match(res.stdout, /JSRENDER_SOURCE_BASELINE_OK/);
		assert.match(res.stdout, /JSRENDER_CSP_GAP_REPRODUCED/);
	});

	//----------------------------------------------------------
	// 7. Offline CLI
	//----------------------------------------------------------

	console.log('\n== 7. Offline precompile CLI ==');

	test('CLI compiles stdin markup to a usable artifact', () => {
		const res = spawnSync(process.execPath, [CSP_CLI, '--name', 'cli'], {
			input: '<p>{{>msg}}</p>', encoding: 'utf8'
		});
		assert.equal(res.status, 0, res.stderr);
		const art = JSON.parse(res.stdout);
		assert.equal(art.f, 'jsr-csp');
		assert.equal(art.v, 1);
		const out = csp.render(art, { msg: '<hi>' });
		assert.equal(out, '<p>&lt;hi&gt;</p>');
	});

	test('CLI compiles positional name=file pairs and --manifest', () => {
		const tmpDir = path.join(__dirname, '.tmp-cli');
		fs.mkdirSync(tmpDir, { recursive: true });
		try {
			const partial = path.join(tmpDir, 'partial.html');
			const manifest = path.join(tmpDir, 'manifest.json');
			fs.writeFileSync(partial, '<i>{{:word}}</i>', 'utf8');
			fs.writeFileSync(manifest, JSON.stringify({
				part: '<i>{{:word}}</i>',
				root: '{{include w tmpl="part"/}}'
			}), 'utf8');

			const r1 = spawnSync(process.execPath, [CSP_CLI, 'w=' + partial], { encoding: 'utf8' });
			assert.equal(r1.status, 0, r1.stderr);
			const art1 = JSON.parse(r1.stdout);
			assert.ok(art1.t.w);
			assert.equal(csp.render(art1, { word: 'X' }), '<i>X</i>');

			const r2 = spawnSync(process.execPath, [CSP_CLI, '--manifest', manifest], { encoding: 'utf8' });
			assert.equal(r2.status, 0, r2.stderr);
			const art2 = JSON.parse(r2.stdout);
			assert.deepEqual(Object.keys(art2.t).sort(), ['part', 'root']);
			const bundle = csp.load(art2);
			assert.equal(bundle.render('root', { w: { word: 'Z' } }), '<i>Z</i>');
		} finally {
			fs.rmSync(tmpDir, { recursive: true, force: true });
		}
	});

	//----------------------------------------------------------
	// 8. Browser entry parity + blocked-globals browser proof (VM)
	//----------------------------------------------------------

	console.log('\n== 8. Browser entry (jsrender.js + csp/jsrender-csp.js) ==');

	const BROWSER_DRIVER = `
		(function () {
			var jsr = window.jsrender;
			var CSP = window.JsRenderCSP;
			var report = { apiMethods: [], coreMethods: [], cases: [], errors: [], cspAttached: !!jsr.csp };
			['precompile','precompileBundle','compileBundle','compileProgram','compileMarkup',
			 'validateArtifact','load','render','renderJson','createCsp'].forEach(function (k) {
				report.apiMethods.push(k + ':' + (typeof (jsr.csp && jsr.csp[k])));
				report.coreMethods.push(k + ':' + (typeof CSP[k]));
			});
			var sink = [];
			jsr.views.helpers({
				side: function (tag, v) { sink.push('side:' + tag); return v; },
				record: function (x) { sink.push('record:' + x + '@' + (this && this.type)); return x; },
				util: { method: function (x) { sink.push('utilMethod:' + x); return 'UM(' + x + ')'; } }
			});
			jsr.views.converters({ up: function (v) { return String(v).toUpperCase(); } });
			jsr.views.tags({
				fullName: function (p) { return p.first + ' ' + p.last; },
				spy: function () { var v = this.tagCtx.view; sink.push('spy:' + v.type + '/' + (v.parent && v.parent.type)); return 'P'; }
			});
			var CASES = __CASES__;
			CASES.forEach(function (c) {
				try {
					var oldEvents, newEvents, oldOut, newOut;
					sink = [];
					if (c.bundle) {
						jsr.templates(c.bundle);
						oldOut = jsr.templates[c.entry].render(c.data);
						oldEvents = sink.slice();
						sink = [];
						var art = jsr.csp.precompileBundle(c.bundle);
						var bundle = jsr.csp.load(JSON.parse(JSON.stringify(art)));
						newOut = bundle.render(c.entry, c.data);
						newEvents = sink.slice();
					} else {
						oldOut = jsr.templates(c.markup).render(c.data);
						oldEvents = sink.slice();
						sink = [];
						var art2 = jsr.csp.precompile(c.markup, { name: c.id });
						newOut = jsr.csp.render(JSON.parse(JSON.stringify(art2)), c.data);
						newEvents = sink.slice();
					}
					report.cases.push({ id: c.id, oldOut: oldOut, newOut: newOut, oldEvents: oldEvents, newEvents: newEvents,
						equal: oldOut === newOut && JSON.stringify(oldEvents) === JSON.stringify(newEvents) });
				} catch (e) {
					report.errors.push(c.id + ': ' + (e && e.message || e));
				}
			});
			window.__BROWSER_REPORT__ = JSON.stringify(report);
		})();
	`;

	const browserCases = [
		{ id: 'b-value-escape', markup: '{{:n}} {{>n}}', data: { n: '<Q>' } },
		{ id: 'b-if-short', markup: '{{if ready && ~side("a",1)}}Y{{else ~side("b",0)}}N{{/if}}', data: { ready: true } },
		{ id: 'b-for-parent', markup: '{{for p}}{{:#index}}{{:name}}/{{:#parent.type}}{{/for}}', data: { p: [{ name: 'A' }, { name: 'B' }] } },
		{ id: 'b-helper-ctx', markup: '{{for p}}{{:~record(name)}}{{/for}}', data: { p: [{ name: 'X' }] } },
		{ id: 'b-helper-method', markup: '{{:~util.method(n)}}', data: { n: 'Z' } },
		{ id: 'b-converter-tag', markup: '{{up:n}} {{fullName person/}}', data: { n: 'hi', person: { first: 'J', last: 'D' } } },
		{
			id: 'b-include-bundle', entry: 'main',
			data: { d: { word: 'OK' }, people: [{ name: 'A' }] },
			bundle: {
				part: '<i>{{:word}}</i>',
				main: '{{include d tmpl="part"/}}{{for people}}{{spy/}}{{/for}}'
			}
		}
	];

	function loadBrowserContext(blockCspGlobals) {
		const sandbox = { console: { log() {}, error() {} } };
		sandbox.window = sandbox;
		sandbox.self = sandbox;
		if (blockCspGlobals) {
			sandbox.__deny = { Function: 0, eval: 0 };
			sandbox.Function = function () { sandbox.__deny.Function++; throw new Error('CSP_DENY_BROWSER_FUNCTION'); };
			sandbox.eval = function () { sandbox.__deny.eval++; throw new Error('CSP_DENY_BROWSER_EVAL'); };
		}
		vm.createContext(sandbox);
		vm.runInContext(fs.readFileSync(BROWSER_ENTRY, 'utf8'), sandbox, { filename: 'jsrender.js' });
		vm.runInContext(fs.readFileSync(CSP_CORE, 'utf8'), sandbox, { filename: 'jsrender-csp.js' });
		return sandbox;
	}

	test('browser UMD entry attaches and exports the same methods as Node entry', () => {
		const ctx = loadBrowserContext(false);
		assert.equal(ctx.jsrender.jsrender, 'v1.2.0');
		assert.ok(ctx.JsRenderCSP, 'window.JsRenderCSP exposed');
		assert.ok(ctx.jsrender.csp, 'window.jsrender.csp auto-attached');
		const driverSource = BROWSER_DRIVER.replace('__CASES__', () => JSON.stringify(browserCases));
		vm.runInContext(driverSource, ctx, { filename: 'browser-driver.js' });
		const raw = ctx.__BROWSER_REPORT__;
		assert.ok(raw, 'browser driver produced a report');
		const rep = JSON.parse(raw);
		assert.deepEqual(rep.errors, [], 'browser driver errors: ' + rep.errors.join('; '));
		assert.equal(rep.cspAttached, true);
		for (const c of rep.cases) {
			assert.ok(c.equal, 'browser parity mismatch: ' + c.id + '\n old=' + JSON.stringify(c.oldOut)
				+ '\n new=' + JSON.stringify(c.newOut) + '\n evOld=' + c.oldEvents + '\n evNew=' + c.newEvents);
		}
		// The bound CSP entry (window.jsrender.csp in browser, require('csp/index')
		// in Node) exposes the identical runtime capability surface.
		const apiMethods = ['precompile', 'precompileBundle', 'compileBundle', 'compileProgram',
			'compileMarkup', 'validateArtifact', 'load', 'render', 'renderJson', 'createCsp'];
		for (const k of apiMethods) {
			assert.equal(typeof ctx.jsrender.csp[k], 'function', 'browser bound api.' + k);
			assert.equal(typeof csp[k], 'function', 'node bound api.' + k);
		}
		// The browser UMD core global and the Node core module export the same
		// offline compiler / validator / factory surface.
		const coreMethods = ['compileProgram', 'compileMarkup', 'compileBundle',
			'precompile', 'precompileBundle', 'validateArtifact', 'createCsp'];
		for (const k of coreMethods) {
			assert.equal(typeof ctx.JsRenderCSP[k], 'function', 'browser core.' + k);
			assert.equal(typeof csp.core[k], 'function', 'node core.' + k);
		}
		assert.equal(ctx.JsRenderCSP.VERSION, csp.core.VERSION);
		assert.equal(ctx.JsRenderCSP.FORMAT, csp.core.FORMAT);
		assert.equal(rep.cases.length, browserCases.length);
	});

	test('browser CSP entry renders JSON artifact with Function/eval blocked in the VM', () => {
		const ctx = loadBrowserContext(true);
		const driver = `
			(function () {
				var CSP = window.JsRenderCSP;
				var jsr = window.jsrender;
				jsr.views.helpers({ shout: function (x) { return 'B(' + x + ')'; } });
				var art = CSP.precompile('{{>safe}} {{:~shout(name)}} {{for p}}{{:#index}}{{:n}}{{/for}}', { name: 'bp' });
				var restored = JSON.parse(JSON.stringify(art));
				var out = jsr.csp.render(restored, { safe: '<z>', name: 'Q', p: [{ n: 1 }, { n: 2 }] });
				window.__BROWSER_PROOF__ = out;
			})();
		`;
		vm.runInContext(driver, ctx, { filename: 'browser-csp-proof.js' });
		assert.equal(ctx.__BROWSER_PROOF__, '&lt;z&gt; B(Q) 0112');
		assert.deepEqual(ctx.__deny, { Function: 0, eval: 0 });
	});

	//----------------------------------------------------------
	// Summary
	//----------------------------------------------------------

	console.log('\n========================================');
	console.log('TOTAL: ' + passed + ' passed, ' + failed + ' failed');
	if (failed) {
		console.log('FAILURES:');
		failures.forEach((f) => console.log(' - ' + f.name + ': ' + String(f.error && f.error.message || f.error).split('\n')[0]));
		process.exitCode = 1;
	} else {
		console.log('FEATURE_TEST_ALL_OK');
	}
}

main().catch((e) => {
	console.error('runner crashed', e);
	process.exit(2);
});
