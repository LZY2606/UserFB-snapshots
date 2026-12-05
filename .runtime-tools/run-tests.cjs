/* Runs a repository mocha test file (e.g. test/tests/plugins/virtual_scroll.js)
 * against the bundled src in jsdom, using the repo's own test/support helpers.
 * Usage: node .runtime-tools/run-tests.cjs <test-file-relative-to-repo>
 * This is a local verification harness; the canonical suite runs via karma. */
const fs = require('fs');
const vm = require('vm');
const path = require('path');
const H = require('./harness.cjs');

const ROOT = H.ROOT;
const target = process.argv[2] || 'test/tests/plugins/virtual_scroll.js';

const dom = H.installDom();
const win = dom.window;
const TomSelect = H.loadTomSelect();
// Mirrors the UMD footer: var tomSelect = function(el,opts){ return new TomSelect(el,opts); }
const tomSelectFn = (el, opts) => {
	const inst = new TomSelect(el, opts);
	if (process.env.DEBUG_LOAD) {
		inst.on('load', (options) => {
			console.error(`[LOAD] lastValue=${JSON.stringify(inst.lastValue)} opts=${Array.isArray(options) ? options.length : typeof options} storeKeys=${Object.keys(inst.options).length} loading=${inst.loading}`);
		});
	}
	return inst;
};
globalThis.tomSelect = tomSelectFn;
globalThis.TomSelect = TomSelect;
win.tomSelect = tomSelectFn;
win.TomSelect = TomSelect;

const chai = require('chai');
globalThis.chai = chai;
globalThis.assert = chai.assert;
globalThis.expect = chai.expect;
globalThis.window.chai = chai;
globalThis.window.assert = chai.assert;
globalThis.window.expect = chai.expect;

// jsdom has no layout: clientHeight/scrollHeight are 0 and setting scrollTop
// fires no scroll event, so the virtual_scroll scroll/keyboard triggers never
// fire. Emulate enough dropdown geometry and always emit the scroll signal that
// a real browser would produce when Tom Select scrolls an option into view.
const patchContentLayout = (content) => {
	if (content.__vtLayoutPatched) return;
	content.__vtLayoutPatched = true;
	let scrollTop = 0;
	Object.defineProperty(content, 'scrollTop', {
		configurable: true,
		get: () => scrollTop,
		set: (v) => { scrollTop = Math.max(0, Number(v) || 0); },
	});
	Object.defineProperty(content, 'clientHeight', { configurable: true, get: () => 200 });
	Object.defineProperty(content, 'offsetHeight', { configurable: true, get: () => 37 });
	Object.defineProperty(content, 'scrollHeight', { configurable: true, get: () => Math.max(600, scrollTop + 200) });
};
const emitScroll = (instance) => {
	try { instance.dropdown_content.dispatchEvent(new globalThis.window.Event('scroll', { bubbles: false })); } catch (e) { /* noop */ }
};
const origScroll = TomSelect.prototype.scroll;
TomSelect.prototype.scroll = function (scrollTop, behavior) {
	patchContentLayout(this.dropdown_content);
	origScroll.call(this, scrollTop, behavior);
	emitScroll(this);
};
const origScrollToOption = TomSelect.prototype.scrollToOption;
TomSelect.prototype.scrollToOption = function (option, behavior) {
	patchContentLayout(this.dropdown_content);
	const r = origScrollToOption.call(this, option, behavior);
	// In jsdom there is no layout/scroll event. The tests trigger pagination by
	// activating the loading_more (or error) sentinel; signal scroll only for
	// those sentinels. Ordinary option activation (including the plugin's
	// active-preservation move) must not fabricate pagination triggers.
	const isSentinel = option && option.classList &&
		(option.classList.contains('loading-more-results') || option.classList.contains('load-error-results'));
	if (isSentinel) setTimeout(() => emitScroll(this), 0);
	return r;
};

// The real syn browser bundle is designed for karma/Chrome; under the Node
// jsdom runner its AMD loader tears down the event loop. Use the deterministic
// shim below (the canonical suite still runs with real syn in karma).
let synOk = false;
if (process.env.USE_REAL_SYN === '1') {
	try {
		const synPath = path.join(ROOT, '.runtime-tools/node_modules/syn/dist/global/syn.js');
		// eslint-disable-next-line global-require
		const syn = require(synPath);
		globalThis.syn = typeof syn === 'function' ? syn : (globalThis.window.syn || syn);
		synOk = typeof globalThis.syn.type === 'function';
	} catch (e) {
		console.warn('syn unavailable, using typing shim:', e.message);
	}
}

if (!synOk) {
	globalThis.syn = {
		type(text, el, cb) {
			const win = globalThis.window;
			const keyEvent = (type, init) => {
				const evt = new win.KeyboardEvent(type, Object.assign({ bubbles: true, cancelable: true, view: win }, init));
				// jsdom does not populate the legacy keyCode/which from the init dict.
				if (init.keyCode !== undefined) {
					Object.defineProperty(evt, 'keyCode', { value: init.keyCode, configurable: true });
					Object.defineProperty(evt, 'which', { value: init.keyCode, configurable: true });
				}
				el.dispatchEvent(evt);
			};
			// Tokens: [down] arrow sequences, the U+0008 backspace char, or one char.
			const tokens = String(text).match(/\[down\]|\x08|./g) || [];
			for (const tok of tokens) {
				if (tok === '[down]') {
					keyEvent('keydown', { key: 'ArrowDown', code: 'ArrowDown', keyCode: 40, which: 40 });
					keyEvent('keyup', { key: 'ArrowDown', code: 'ArrowDown', keyCode: 40, which: 40 });
				} else if (tok === '\x08') {
					el.value = el.value.slice(0, -1);
					keyEvent('keydown', { key: 'Backspace', code: 'Backspace', keyCode: 8, which: 8 });
					keyEvent('keyup', { key: 'Backspace', code: 'Backspace', keyCode: 8, which: 8 });
					el.dispatchEvent(new win.Event('input', { bubbles: true }));
				} else {
					el.value += tok;
					keyEvent('keydown', { key: tok, keyCode: tok.charCodeAt(0), which: tok.charCodeAt(0) });
					el.dispatchEvent(new win.Event('input', { bubbles: true }));
				}
			}
			if (typeof cb === 'function') setTimeout(cb, 5);
		},
		click(el, cb) {
			el.dispatchEvent(new globalThis.window.MouseEvent('mousedown', { bubbles: true, cancelable: true, view: globalThis.window }));
			el.dispatchEvent(new globalThis.window.MouseEvent('click', { bubbles: true, cancelable: true, view: globalThis.window }));
			if (typeof cb === 'function') setTimeout(cb, 100);
		},
	};
}

const registry = [];
const afterHooks = [];
globalThis.describe = (name, fn) => { try { fn(); } catch (e) { console.error('describe error:', name, e); } };
globalThis.it = (label, fn) => registry.push({ label, fn });
globalThis.after = (fn) => afterHooks.push(fn);
globalThis.before = () => {};
globalThis.beforeEach = () => {};
globalThis.afterEach = (fn) => afterHooks.push(fn);

const runFile = (rel) => {
	const code = fs.readFileSync(path.join(ROOT, rel), 'utf8');
	vm.runInThisContext(code, { filename: rel });
};

runFile('test/support/base.js');
runFile('test/support/async.js');

// Support scripts assign helpers onto the jsdom `window` and declare others as
// script globals on the Node global; the test file resolves bare identifiers via
// the Node global, so bridge the window-hosted helpers both ways.
for (const k of ['setup_test', 'it_n', 'teardownLast', 'ABTestSingle']) {
	if (win[k] && !globalThis[k]) globalThis[k] = win[k];
	if (globalThis[k] && !win[k]) win[k] = globalThis[k];
}
globalThis.assert = chai.assert;
globalThis.expect = chai.expect;

runFile(target);

(async () => {
	console.error('registry size =', registry.length, '| syn type =', typeof (globalThis.syn && globalThis.syn.type));
	process.on('exit', (code) => console.error('RUNNER EXIT code =', code));
	process.on('unhandledRejection', (e) => console.error('UNHANDLED REJECTION', e && e.stack ? e.stack : e));
	process.on('uncaughtException', (e) => console.error('UNCAUGHT EXCEPTION', e && e.stack ? e.stack : e));
	let failures = 0;
	const withTimeout = (p, ms, label) => Promise.race([
		Promise.resolve(p),
		new Promise((_, reject) => setTimeout(() => reject(new Error('test timeout: ' + label)), ms)),
	]);
	for (const t of registry) {
		if (process.env.ONLY) {
			const needles = process.env.ONLY.split(',').map((s) => s.trim()).filter(Boolean);
			if (!needles.some((n) => t.label.includes(n))) continue;
		}
		console.error('START', t.label);
		try {
			const ret = t.fn();
			if (ret && typeof ret.then === 'function') await withTimeout(ret, 45000, t.label);
			console.log('  ok -', t.label);
		} catch (e) {
			failures++;
			console.error('FAIL -', t.label);
			console.error(e && e.stack ? e.stack : e);
		}
		console.error('DONE', t.label);
	}
	for (const fn of afterHooks) {
		try { fn(); } catch (e) { console.error('after hook error', e); }
	}
	console.log(`\n${registry.length - failures}/${registry.length} passed (${target})`);
	process.exit(failures ? 1 : 0);
})();
