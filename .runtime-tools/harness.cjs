/* Local verification harness for the virtual_scroll work.
 * Mirrors task_support/runtime_smoke.cjs: bundles src/tom-select.complete.ts
 * with esbuild and runs it inside a jsdom window. Not part of the shipped library.
 */
const path = require('path');
const assert = require('node:assert/strict');
const { JSDOM } = require('jsdom');
const esbuild = require('esbuild');

const ROOT = path.resolve(__dirname, '..');

function installDom(html) {
	const dom = new JSDOM(html || '<!doctype html><html><body></body></html>', {
		url: 'https://example.test/',
		pretendToBeVisual: true,
	});
	const w = dom.window;
	const bindFns = ['getComputedStyle', 'requestAnimationFrame', 'cancelAnimationFrame', 'addEventListener', 'removeEventListener'];
	for (const k of [
		'window', 'document', 'navigator', 'Element', 'HTMLElement', 'HTMLInputElement',
		'HTMLSelectElement', 'HTMLTextAreaElement', 'Node', 'Event', 'CustomEvent',
		'MutationObserver', 'getComputedStyle', 'requestAnimationFrame', 'cancelAnimationFrame',
		'ShadowRoot', 'NodeList', 'HTMLCollection', 'SVGElement', 'DOMParser',
		'addEventListener', 'removeEventListener', 'MouseEvent', 'KeyboardEvent', 'InputEvent',
		'DOMException',
	]) {
		if (w[k]) {
			Object.defineProperty(globalThis, k, {
				value: typeof w[k] === 'function' && bindFns.includes(k) ? w[k].bind(w) : w[k],
				configurable: true,
				writable: true,
			});
		}
	}
	global.ResizeObserver = class {
		observe() {}
		unobserve() {}
		disconnect() {}
	};
	w.matchMedia = () => ({ matches: false, addListener() {}, removeListener() {}, addEventListener() {}, removeEventListener() {} });
	w.scrollTo = () => {};
	if (!globalThis.requestAnimationFrame) {
		globalThis.requestAnimationFrame = (cb) => setTimeout(() => cb(Date.now()), 0);
	}
	return dom;
}

let bundleCache = null;
function loadTomSelect() {
	if (bundleCache) return bundleCache;
	const out = esbuild.buildSync({
		entryPoints: [path.join(ROOT, 'src/tom-select.complete.ts')],
		bundle: true,
		platform: 'node',
		format: 'cjs',
		write: false,
		nodePaths: [path.join(ROOT, '.runtime-tools/node_modules')],
		external: ['moment', 'react', 'react-dom', 'react/jsx-runtime'],
		target: 'es2018',
		jsx: 'automatic',
		tsconfigRaw: { compilerOptions: { experimentalDecorators: true } },
		loader: { '.js': 'ts', '.scss': 'empty', '.css': 'empty' },
		alias: { shared: path.join(ROOT, 'src/shared') },
		define: { 'process.env.NODE_ENV': '"test"', __VERSION__: '"seed"', VERSION: '"seed"', __DEV__: 'false', __TEST__: 'false' },
	});
	const m = { exports: {} };
	const localRequire = require;
	new Function('module', 'exports', 'require', out.outputFiles[0].text)(m, m.exports, (id) => {
		if (id.startsWith('react')) return require(path.join(ROOT, '.runtime-tools/node_modules', id));
		return localRequire(id);
	});
	bundleCache = m.exports.default || m.exports;
	return bundleCache;
}

const wait = (ms = 0) => new Promise((resolve) => setTimeout(resolve, ms));

function setup(TomSelect, { html = '<input type="text">', options = {}, attach = true } = {}) {
	const container = document.createElement('div');
	container.setAttribute('data-test-root', '');
	document.body.appendChild(container);
	container.innerHTML = html;
	const input = container.firstElementChild;
	const instance = new TomSelect(input, Object.assign({
		plugins: ['virtual_scroll'],
		labelField: 'value',
		valueField: 'value',
		searchField: 'value',
		refreshThrottle: 0,
		loadThrottle: 0,
	}, options));
	return { container, input, instance };
}

function typeQuery(instance, text) {
	instance.control_input.value = text;
	instance.control_input.dispatchEvent(new window.Event('input', { bubbles: true }));
}

function clearQuery(instance) {
	typeQuery(instance, '');
}

function scrollDropdown(instance) {
	instance.dropdown_content.dispatchEvent(new window.Event('scroll', { bubbles: false }));
}

function clickRetry(instance) {
	const btn = instance.dropdown_content.querySelector('[data-action="retry-load-more"]');
	if (!btn) throw new Error('retry button not found');
	btn.dispatchEvent(new window.MouseEvent('click', { bubbles: true, cancelable: true, view: window }));
	return btn;
}

function optionValues(instance) {
	return Object.keys(instance.options);
}

function renderedValues(instance) {
	return Array.from(instance.dropdown_content.querySelectorAll('.option[data-value], .ts-option[data-value]'))
		.map((el) => el.dataset.value);
}

/* Minimal sequential test runner */
const tests = [];
function test(name, fn) { tests.push({ name, fn }); }

async function run() {
	let failures = 0;
	for (const t of tests) {
		try {
			await t.fn();
			console.log('  ok -', t.name);
		} catch (e) {
			failures++;
			console.error('FAIL -', t.name);
			console.error(e && e.stack ? e.stack : e);
		}
	}
	console.log(`\n${tests.length - failures}/${tests.length} passed`);
	process.exit(failures ? 1 : 0);
}

module.exports = {
	path, assert, installDom, loadTomSelect, wait, setup, typeQuery, clearQuery,
	scrollDropdown, clickRetry, optionValues, renderedValues, test, run, ROOT,
};
