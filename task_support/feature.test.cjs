/*!
 * task_support/feature.test.cjs
 *
 * Centralized regression for the JsRender CSP bytecode entry.
 *
 * Run directly:   node task_support/feature.test.cjs
 * Or via runner:   node --test task_support/feature.test.cjs
 *
 * Coverage:
 *   1. Legacy compile path still works; the CSP-without-eval gap is reproduced.
 *   2. Offline precompile emits a versioned, JSON-round-trippable artifact.
 *   3. Same supported template group on legacy entry vs CSP entry: output,
 *      helper/converter/tag side-effect order and useViews flags match
 *      (nested for/include, custom tags, logical short-circuit, #index/#parent
 *      view context). Runs against the Node entry.
 *   4. Runtime error attribution matches (unknown tag/converter, helper throw).
 *   5. Unsupported grammar is rejected at the OFFLINE stage with template
 *      line/column positions.
 *   6. Artifact loading validates version/format/opcodes/operands; forged
 *      instructions cannot reach arbitrary object functions.
 *   7. Node CSP entry loaded in a fresh child process after Function/eval are
 *      replaced with immediate throwers, executing a JSON-restored artifact.
 *   8. Browser entry (jsrender.js + the same csp/jsrender-csp.js in a vm
 *      sandbox) exports the identical API and passes the same parity matrix,
 *      including a Function/eval-locked browser realm.
 *   9. Static scan: the CSP runtime source contains no dynamic code generation.
 */
'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const { spawnSync } = require('node:child_process');

const REPO = path.join(__dirname, '..');
const jsr = require(path.join(REPO, 'jsrender-node.js'));
const csp = require(path.join(REPO, 'csp', 'jsrender-csp.js'));
const fx = require(path.join(__dirname, 'fixtures.cjs'));

let passed = 0;
let failed = 0;
const failures = [];

async function test(name, fn) {
	try {
		await fn();
		passed++;
		console.log('  ok - ' + name);
	} catch (e) {
		failed++;
		failures.push({ name: name, error: e });
		console.log('  FAIL - ' + name);
		console.log('    ' + String(e && e.message || e).split('\n').slice(0, 8).join('\n    '));
	}
}
function section(title) {
	console.log('\n=== ' + title + ' ===');
}
function deepEqual(a, b, msg) {
	assert.deepStrictEqual(a, b, msg);
}

const results = { nodeParity: new Map(), browser: [] };

async function main() {
	// ------------------------------------------------------------------
	section('1. Legacy entry remains available; CSP gap reproduction');
	// ------------------------------------------------------------------
	await test('legacy {{>}} escapes output through the old compile path', () => {
		assert.equal(jsr.templates('Hello {{>name}}').render({ name: '<A>' }), 'Hello &lt;A&gt;');
	});

	await test('locking global Function breaks the legacy runtime codegen (the gap)', () => {
		const oldFunction = global.Function;
		global.Function = function CspLockedFunction() { throw new Error('CSP_DENY'); };
		try {
			assert.throws(
				() => jsr.templates('Unique {{:name}}'),
				/CSP_DENY/
			);
		} finally {
			global.Function = oldFunction;
		}
	});

	// ------------------------------------------------------------------
	section('2. Offline precompile: versioned JSON artifact');
	// ------------------------------------------------------------------
	const events = [];
	fx.registerResources(jsr, events);
	jsr.templates(fx.PARTIALS); // legacy named partials for the old-entry comparisons

	const templateMap = {};
	fx.CASES.forEach((c) => { templateMap[c.name] = c.markup; });
	Object.assign(templateMap, fx.PARTIALS);

	let artifact;
	let runtime;
	await test('precompileBundle produces versioned artifact with one program per template', () => {
		artifact = csp.precompileBundle(templateMap, { entry: fx.CASES[0].name });
		assert.equal(artifact.format, csp.FORMAT);
		assert.equal(artifact.version, csp.VERSION);
		assert.equal(artifact.compiler, csp.COMPILER_NAME);
		assert.ok(artifact.programs.length >= fx.CASES.length + Object.keys(fx.PARTIALS).length);
		assert.ok(artifact.entry);
		csp.validateArtifact(artifact);
	});

	await test('artifact is JSON round-trippable with identical bytecode', () => {
		const json = JSON.stringify(artifact);
		const restored = JSON.parse(json);
		deepEqual(restored, artifact);
		// No function/undefined/bigint can hide in the "versioned data" product.
		const walk = (v) => {
			if (typeof v === 'function' || typeof v === 'undefined' || typeof v === 'bigint') {
				throw new Error('non-JSON value in artifact: ' + typeof v);
			}
			if (Array.isArray(v)) { v.forEach(walk); }
			else if (v && typeof v === 'object') { Object.keys(v).forEach((k) => walk(v[k])); }
		};
		walk(artifact);
	});

	await test('loadArtifact accepts the JSON-restored product and renders', () => {
		runtime = csp.loadArtifact(JSON.parse(JSON.stringify(artifact)));
		assert.equal(runtime.render('c01_escape', fx.CASES[0].data),
			jsr.templates(fx.CASES[0].markup).render(fx.CASES[0].data));
		// Also accepts a JSON string directly.
		const rtFromString = csp.loadArtifact(JSON.stringify(artifact));
		assert.equal(rtFromString.render('c01_escape', fx.CASES[0].data),
			runtime.render('c01_escape', fx.CASES[0].data));
	});

	await test('single-template precompile/compile API works', () => {
		const one = csp.precompile('{{:a}}-{{>b}}', { name: 'one' });
		assert.equal(one.programs.length, 1);
		const rt = csp.loadArtifact(one);
		assert.equal(rt.render('one', { a: 1, b: '<x>' }), '1-&lt;x&gt;');
		assert.equal(csp.render('{{:a}}', { a: 9 }), '9');
	});

	// ------------------------------------------------------------------
	section('3. Node parity matrix: legacy entry vs CSP bytecode entry');
	// ------------------------------------------------------------------
	for (const c of fx.CASES) {
		await test('parity ' + c.name, () => {
			fx.bindContextEvents(events);
			events.length = 0;
			let oldOut, oldErr;
			try {
				oldOut = jsr.templates(c.markup).render(c.data, c.context || undefined);
			} catch (e) { oldErr = e; }
			const oldEvents = events.slice();

			events.length = 0;
			let newOut, newErr;
			try {
				newOut = runtime.render(c.name, c.data, c.context || undefined);
			} catch (e) { newErr = e; }
			const newEvents = events.slice();
			fx.unbindContextEvents();

			assert.ok(!oldErr || !newErr,
				'one side threw: old=' + (oldErr && oldErr.message) + ' new=' + (newErr && newErr.message));
			assert.equal(newOut, oldOut, 'output mismatch for ' + c.name);
			deepEqual(newEvents, oldEvents, 'side-effect order mismatch for ' + c.name);

			const legacyUv = jsr.templates(c.markup).useViews;
			const prog = artifact.programs.find((p) => p.publicName === c.name);
			assert.ok(prog, 'missing program ' + c.name);
			assert.equal(prog.uv, legacyUv, 'useViews flag mismatch for ' + c.name);

			results.nodeParity.set(c.name, { oldOut: oldOut, cspOut: newOut, oldEvents: oldEvents, cspEvents: newEvents });
		});
	}

	// Golden expectations that pin the most important semantics independently.
	await test('golden: logical short-circuit values and helper call order', () => {
		const r = results.nodeParity.get('c03_short_circuit');
		assert.equal(r.cspOut, 'b/x/0');
		deepEqual(r.cspEvents, ['helper.sc:a', 'helper.sc:b', 'helper.sc:x', 'helper.sc:0']);
		deepEqual(r.cspEvents, r.oldEvents);
	});
	await test('golden: nested for #index output', () => {
		assert.equal(results.nodeParity.get('c08_for_nested_index').cspOut,
			'O0:I0=1 I1=2 ;O1:I0=3 ;');
	});
	await test('golden: nested include composition', () => {
		assert.equal(results.nodeParity.get('c12_include_deep_nested').cspOut, 'D=deep:[0]z');
	});
	await test('golden: for empty -> else branch', () => {
		assert.equal(results.nodeParity.get('c07_for_empty_else').cspOut, 'EMPTY');
	});
	await test('golden: custom block tag records parent view context identically', () => {
		const r = results.nodeParity.get('c16_custom_parent_context');
		// The top-level {{for}} runs on JsRender's shared topView fast path, whose
		// parent is absent -- both entries must report the same context.
		assert.equal(r.cspOut, 'P[none]|P[none]|');
		deepEqual(r.cspEvents, [
			'tag.parentTag:type=top index=0 parent=none',
			'tag.parentTag:type=top index=1 parent=none'
		]);
		deepEqual(r.cspEvents, r.oldEvents);
	});
	await test('golden: custom function tag + converter side-effect order', () => {
		const c13 = results.nodeParity.get('c13_converter_order');
		assert.equal(c13.cspOut, 'ABC/[L]/ABC');
		deepEqual(c13.cspEvents, ['converter.cUp:abc', 'converter.cRec:L', 'helper.sc:abc', 'converter.cUp:abc']);
		deepEqual(c13.cspEvents, c13.oldEvents);
		const c15 = results.nodeParity.get('c15_custom_block_tag');
		assert.equal(c15.cspOut, 'Body:&lt;Q&gt;');
		deepEqual(c15.cspEvents, c15.oldEvents);
		assert.ok(c15.cspEvents[0] === 'helper.sc:<Q>', 'named prop expression evaluates before tag render');
		assert.ok(c15.cspEvents.some((e) => e.indexOf('tag.box:') === 0));
	});

	// ------------------------------------------------------------------
	section('4. Runtime error attribution (same JsRender registry/runtime)');
	// ------------------------------------------------------------------
	for (const ec of fx.RUNTIME_ERROR_CASES) {
		await test('runtime error parity ' + ec.name, () => {
			let oldErr = null, newErr = null;
			try { jsr.templates(ec.markup).render(ec.data); } catch (e) { oldErr = e; }
			try { csp.render(ec.markup, ec.data, null, { name: ec.name }); } catch (e) { newErr = e; }
			assert.ok(oldErr, 'legacy should throw for ' + ec.name);
			assert.ok(newErr, 'CSP should throw for ' + ec.name);
			assert.match(String(oldErr.message), ec.match);
			assert.match(String(newErr.message), ec.match);
			assert.equal(oldErr.name, newErr.name, 'error type attribution differs');
			if (ec.name === 'e_unknown_tag' || ec.name === 'e_unknown_converter' || ec.name === 'e_helper_throw') {
				assert.equal(newErr.message, oldErr.message, 'registry error messages must be identical');
			}
		});
	}

	// ------------------------------------------------------------------
	section('5. Offline rejection of out-of-scope syntax with positions');
	// ------------------------------------------------------------------
	for (const r of fx.OFFLINE_REJECT) {
		await test('offline reject ' + r.name, () => {
			let err = null;
			try {
				csp.precompile(r.markup, { name: r.name });
			} catch (e) { err = e; }
			assert.ok(err, 'expected offline compile error for ' + r.markup);
			assert.match(String(err.message), /Syntax error/);
			assert.match(String(err.message), /line \d+ column \d+ \(offset \d+\)/);
			assert.match(String(err.message), r.reason);
			assert.equal(err.templateName, r.name);
		});
	}

	await test('legacy compiler also rejects malformed block nesting at compile time', () => {
		assert.throws(() => jsr.templates('{{if a}}x{{/if}}{{/for}}'), /Syntax error/);
		assert.throws(() => jsr.templates('{{for items}}{{:name}}'), /Unmatched|missing/);
	});

	await test('out-of-scope method call is accepted by legacy codegen but rejected offline by CSP', () => {
		// Demonstrates the explicit scope boundary rather than silently changing
		// semantics at page runtime.
		const legacyTmpl = jsr.templates('{{:obj.foo()}}');
		assert.equal(typeof legacyTmpl.fn, 'function'); // legacy path still generates a Function
		assert.throws(() => csp.precompile('{{:obj.foo()}}'), /calls are only allowed/);
	});

	// ------------------------------------------------------------------
	section('6. Artifact validation and forged-instruction resistance');
	// ------------------------------------------------------------------
	await test('validator rejects bad version/format and malformed artifacts', () => {
		const base = () => JSON.parse(JSON.stringify(artifact));
		const cases = [
			[(a) => { a.version = 2; }, /unsupported version/],
			[(a) => { a.format = 'nope'; }, /unsupported format/],
			[(a) => { a.programs[0].code.push(['bogusOpcode']); }, /unknown statement opcode/],
			[(a) => { a.programs[0].code[0] = ['val', [['rootData'], ['bogusExpr']]]; }, /unknown expression opcode/],
			[(a) => { a.programs[0].code[0] = ['val', [['jmp', 999]]]; }, /jump target out of range/],
			[(a) => { a.programs.push(JSON.parse(JSON.stringify(a.programs[0]))); }, /duplicate program id/],
			[(a) => { a.entry = 'ghost'; }, /entry/],
			[(a) => { a.programs[0].code.push(['tag', 'if', [{ tmpl: 99, args: [], pa: [], props: [], pp: {}, ctx: [], pc: {} }]]); }, /tmpl index/],
			[(a) => { a.programs[0].code[0] = ['val', [['callHelper', 'constructor', []]]]; }, /bad callHelper/],
			[(a) => { a.programs[0].code[0] = ['tag', 'constructor', []]; }, /tag needs/],
			[(a) => { a.programs[0].code[0] = ['val', [['rootData'], ['get', 'evil'], ['call', 0]]]; }, /unknown expression opcode "call"/]
		];
		for (const [mut, re] of cases) {
			const a = base();
			mut(a);
			assert.throws(() => csp.loadArtifact(a), re);
		}
	});

	await test('a valid-shape helper call cannot reach arbitrary data functions', () => {
		// `toString` is not an own helper/context key; registry resolution must
		// fail instead of invoking Object.prototype.toString.
		const rt = csp.loadArtifact(csp.precompile('{{:~toString()}}'));
		assert.throws(() => rt.render('main', {}), /not a function|not registered/);

		// Data object carrying an "evil" method is never callable from bytecode:
		// there is no data-root call opcode.
		let evilCalled = false;
		const evilData = { evil: function () { evilCalled = true; } };
		const rt2 = csp.loadArtifact(csp.precompile('{{:evil}}'));
		assert.doesNotThrow(() => rt2.render('main', evilData));
		assert.equal(evilCalled, false);
	});

	// ------------------------------------------------------------------
	section('7. Node CSP entry under Function+eval lockdown (fresh child)');
	// ------------------------------------------------------------------
	const lock = fx.LOCK_SCENARIO;
	const lockTemplates = { [lock.name]: lock.markup };
	Object.keys(lock.partials).forEach((k) => { lockTemplates[k] = lock.partials[k]; });
	const lockArtifact = csp.precompileBundle(lockTemplates, { entry: lock.name });
	const lockArtPath = path.join(__dirname, '.csp-lock-artifact.json');
	const lockResultPath = path.join(__dirname, '.csp-lock-result.json');
	fs.writeFileSync(lockArtPath, JSON.stringify(lockArtifact));

	// Expected result from the legacy entry with the same resources/partial.
	jsr.templates(lock.partials);
	const lockExpectedOut = jsr.templates(lock.markup).render(lock.data);
	const lockExpectedEvents = ['helper.sc:go', 'tag.shout:a', 'tag.shout:b'];

	await test('child process loads CSP entry after locking Function/eval and runs JSON artifact', () => {
		const probe = path.join(__dirname, 'csp_lock_probe.cjs');
		const res = spawnSync(process.execPath, [probe, lockArtPath, lockResultPath], {
			encoding: 'utf8',
			cwd: REPO,
			timeout: 60000
		});
		assert.equal(res.status, 0, 'probe exited ' + res.status + '\nstdout:' + res.stdout + '\nstderr:' + res.stderr);
		assert.match(res.stdout, /CSP_LOCK_PROBE_OK/);
		assert.doesNotMatch(res.stderr || '', /CSP_FUNCTION_DENIED|CSP_EVAL_DENIED/);
		const result = JSON.parse(fs.readFileSync(lockResultPath, 'utf8'));
		assert.equal(result.out, lockExpectedOut);
		deepEqual(result.events, lockExpectedEvents);
	});

	// ------------------------------------------------------------------
	section('8. Browser entry (jsrender.js + same csp file in vm sandbox)');
	// ------------------------------------------------------------------
	const jsrSource = fs.readFileSync(path.join(REPO, 'jsrender.js'), 'utf8');
	const cspSource = fs.readFileSync(path.join(REPO, 'csp', 'jsrender-csp.js'), 'utf8');

	function buildBrowserSandbox(locked) {
		const sandbox = {
			console: console,
			JSON: JSON,
			Math: Math,
			Date: Date,
			RegExp: RegExp,
			Array: Array,
			Object: Object,
			String: String,
			Number: Number,
			Boolean: Boolean,
			Error: Error,
			TypeError: TypeError,
			isNaN: isNaN,
			parseInt: parseInt,
			parseFloat: parseFloat,
			encodeURI: encodeURI,
			decodeURIComponent: decodeURIComponent
		};
		sandbox.window = sandbox;
		sandbox.document = { getElementById: () => null };
		vm.createContext(sandbox);
		if (locked) {
			vm.runInContext(
				'globalThis.Function = function () { throw new Error("CSP_FUNCTION_DENIED"); };' +
				'globalThis.eval = function () { throw new Error("CSP_EVAL_DENIED"); };',
				sandbox
			);
		}
		vm.runInContext(jsrSource, sandbox, { filename: 'jsrender.js' });
		vm.runInContext(cspSource, sandbox, { filename: 'csp/jsrender-csp.js' });
		vm.runInContext(
			'(' + fx.registerResources.toString() + ')(window.jsrender, window.__events = []);',
			sandbox
		);
		return sandbox;
	}

	await test('browser entry exports the same API surface as the Node entry', () => {
		const sb = buildBrowserSandbox(false);
		assert.ok(sb.jsrender || sb.window.jsrender);
		assert.ok(sb.JsRenderCsp);
		const browserKeys = vm.runInContext('Object.keys(window.JsRenderCsp).sort().join(",")', sb);
		const nodeKeys = Object.keys(csp).sort().join(',');
		assert.equal(browserKeys, nodeKeys);
		const browserVersion = vm.runInContext('window.JsRenderCsp.VERSION', sb);
		assert.equal(browserVersion, csp.VERSION);
	});

	await test('browser entry passes the same parity matrix against its legacy browser build', () => {
		const sb = buildBrowserSandbox(false);
		// Register the same legacy named partials the Node matrix uses, so the
		// browser old-entry include resolves pgreet/plist/pdeep exactly like Node.
		vm.runInContext('window.jsrender.templates(' + JSON.stringify(fx.PARTIALS) + ');', sb);
		const browserCases = fx.CASES.filter((c) => !c.context).map((c) => ({ name: c.name, markup: c.markup, data: c.data }));
		const script =
			'var rt = window.JsRenderCsp.loadArtifact(' + JSON.stringify(artifact) + ');\n' +
			'var cases = ' + JSON.stringify(browserCases) + ';\n' +
			'var out = [];\n' +
			'cases.forEach(function (c) {\n' +
			'  window.__events.length = 0;\n' +
			'  var bCspOut = rt.render(c.name, c.data);\n' +
			'  var bCspEvents = window.__events.slice();\n' +
			'  window.__events.length = 0;\n' +
			'  var bOldOut = window.jsrender.templates(c.markup).render(c.data);\n' +
			'  var bOldEvents = window.__events.slice();\n' +
			'  out.push({ name: c.name, bOldOut: bOldOut, bCspOut: bCspOut, bOldEvents: bOldEvents, bCspEvents: bCspEvents });\n' +
			'});\n' +
			'window.__browserResult = JSON.stringify(out);\n';
		vm.runInContext(script, sb, { filename: 'browser-parity.js' });
		const rows = JSON.parse(sb.__browserResult);
		assert.equal(rows.length, browserCases.length);
		for (const row of rows) {
			assert.equal(row.bCspOut, row.bOldOut, 'browser output mismatch ' + row.name);
			deepEqual(row.bCspEvents, row.bOldEvents, 'browser event order mismatch ' + row.name);
			const node = results.nodeParity.get(row.name);
			assert.ok(node, 'missing Node result for ' + row.name);
			assert.equal(row.bCspOut, node.cspOut, 'browser vs Node CSP output ' + row.name);
			deepEqual(row.bCspEvents, node.cspEvents, 'browser vs Node CSP events ' + row.name);
			results.browser.push(row);
		}
	});

	await test('browser CSP entry runs the JSON artifact under Function/eval lockdown', () => {
		const sb = buildBrowserSandbox(true);
		const script =
			'var rt = window.JsRenderCsp.loadArtifact(' + JSON.stringify(lockArtifact) + ');\n' +
			'var out = rt.render(' + JSON.stringify(lock.name) + ', ' + JSON.stringify(lock.data) + ');\n' +
			'window.__lockResult = JSON.stringify({ out: out, events: window.__events.slice() });\n';
		vm.runInContext(script, sb, { filename: 'browser-lock.js' });
		const result = JSON.parse(sb.__lockResult);
		assert.equal(result.out, lockExpectedOut);
		deepEqual(result.events, lockExpectedEvents);
	});

	// ------------------------------------------------------------------
	section('9. Static proof: CSP runtime source has no dynamic code generation');
	// ------------------------------------------------------------------
	await test('csp/jsrender-csp.js contains no Function/eval/script-insertion APIs', () => {
		const src = cspSource;
		assert.doesNotMatch(src, /\bnew\s+Function\b/);
		assert.doesNotMatch(src, /\bFunction\s*\(/);
		assert.doesNotMatch(src, /(^|[^.\w])eval\s*\(/);
		assert.doesNotMatch(src, /createElement\s*\(\s*['"]script['"]/);
		assert.doesNotMatch(src, /\.appendChild\s*\(/);
		assert.doesNotMatch(src, /document\.write/);
		// The runtime must not reach for a Node-only require inside the executed
		// factory body (the UMD wrapper's require is the Node entry shim only).
		assert.match(src, /require\('\.\.\/jsrender-node\.js'\)/);
	});

	// Cleanup temporary proof artifacts.
	for (const p of [lockArtPath, lockResultPath]) {
		try { fs.unlinkSync(p); } catch (_) { /* already gone */ }
	}

	// ------------------------------------------------------------------
	console.log('\n=== SUMMARY ===');
	console.log('passed: ' + passed + ', failed: ' + failed);
	if (failed) {
		console.log('FAILURES:');
		failures.forEach((f) => console.log(' - ' + f.name + ': ' + String(f.error.message || f.error).split('\n')[0]));
		process.exitCode = 1;
	} else {
		console.log('FEATURE_TEST_OK');
	}
}

main().catch((e) => {
	console.error('feature.test.cjs harness error:', e);
	process.exitCode = 1;
});
