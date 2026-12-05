/* Executes the new docs local-loader demo (njk HTML + script) against the bundled
 * source in jsdom to verify the documented flow works with the new plugin. */
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const H = require('./harness.cjs');

H.installDom();
const TomSelect = H.loadTomSelect();
globalThis.TomSelect = TomSelect;
globalThis.window.TomSelect = TomSelect;

const njk = fs.readFileSync(path.join(H.ROOT, 'doc_src/pages/plugins/virtual_scroll.njk'), 'utf8');
function extractSet(name) {
	const start = njk.indexOf(`{% set ${name} %}`);
	const bodyStart = njk.indexOf('%}', start) + 2;
	const end = njk.indexOf('{% endset %}', bodyStart);
	return njk.slice(bodyStart, end);
}

const html = extractSet('local_html');
const script = extractSet('local_script');

const root = document.createElement('div');
document.body.appendChild(root);
root.innerHTML = html;

// Run the demo IIFE in the global context so its free variables resolve to our globals.
vm.runInThisContext(script, { filename: 'local-scroll-demo.js' });

const input = document.querySelector('#local-scroll-search');
const ts = input.tomselect;
if (!ts) throw new Error('demo did not create a TomSelect instance');
const failToggle = document.querySelector('#local-fail-page2');
const status = document.querySelector('#local-demo-status');

const order = () => Array.from(ts.dropdown_content.querySelectorAll('[role="option"]')).map((el) => el.dataset.value);
const wait = H.wait;

(async () => {
	// Type 'ab' and let page 0 load (50ms throttle + 350ms latency).
	ts.control_input.value = 'ab';
	ts.control_input.dispatchEvent(new window.Event('input', { bubbles: true }));
	await wait(950);
	if (Object.keys(ts.options).length !== 3) throw new Error('page0 should have 3 options, got ' + Object.keys(ts.options).length);
	console.log('page0 ok:', order().join(','), '| status:', status.textContent);

	// Activate the loading sentinel and dispatch scroll (jsdom has no layout).
	let sentinel = ts.dropdown_content.querySelector('.loading-more-results');
	if (!sentinel) throw new Error('loading sentinel missing after page0');
	ts.setActiveOption(sentinel);
	ts.dropdown_content.dispatchEvent(new window.Event('scroll'));

	// Page 2 is armed to fail after 350ms.
	await wait(600);
	if (failToggle.checked) throw new Error('failure arm should be consumed (checkbox unchecked)');
	const errFooter = ts.dropdown_content.querySelector('.load-error-results');
	const retryBtn = ts.dropdown_content.querySelector('.retry-load-more');
	if (!errFooter || !retryBtn) throw new Error('retry footer/button should be rendered after failure');
	console.log('failure UI ok | status:', status.textContent);

	// Click Retry -> same cursor, succeeds after 350ms.
	retryBtn.click();
	await wait(600);
	if (ts.dropdown_content.querySelector('.load-error-results')) throw new Error('error footer should clear after retry success');
	if (Object.keys(ts.options).length !== 5) throw new Error('merged store should have 5 unique values, got ' + Object.keys(ts.options).length);
	const dup = ts.options['ab-dup'];
	if (!dup || dup.title !== 'ab · duplicate (updated label)') throw new Error('dup should be updated: ' + JSON.stringify(dup && dup.title));
	const o = order();
	if (JSON.stringify(o) !== JSON.stringify(['ab-p0-0', 'ab-dup', 'ab-p0-2', 'ab-p1-0', 'ab-p1-2'])) {
		throw new Error('order/position wrong: ' + o.join(','));
	}
	if (o.indexOf('ab-dup') !== 1) throw new Error('dup must keep first position');
	console.log('retry+merge ok:', o.join(','), '| dup title:', dup.title);

	// Switch to abc and back to ab: cache restore, no refetch of ab pages.
	ts.control_input.value = 'abc';
	ts.control_input.dispatchEvent(new window.Event('input', { bubbles: true }));
	await wait(950);
	if (Object.keys(ts.options).filter((k) => k.startsWith('abc-')).length !== 3) throw new Error('abc page should load');
	ts.control_input.value = 'ab';
	ts.control_input.dispatchEvent(new window.Event('input', { bubbles: true }));
	await wait(500);
	const restored = order();
	if (JSON.stringify(restored) !== JSON.stringify(['ab-p0-0', 'ab-dup', 'ab-p0-2', 'ab-p1-0', 'ab-p1-2'])) {
		throw new Error('ab cache restore wrong: ' + restored.join(','));
	}
	console.log('query switch restore ok:', restored.join(','));

	// Reset button re-mounts the demo.
	document.querySelector('#local-demo-reset').click();
	await wait(50);
	const ts2 = document.querySelector('#local-scroll-search').tomselect;
	if (!ts2 || ts2 === ts) throw new Error('reset should create a fresh instance');
	if (!failToggle.checked) throw new Error('reset should re-arm the failure toggle');
	console.log('reset ok');

	ts2.destroy();
	console.log('DOCS DEMO FLOW PASSED');
	process.exit(0);
})().catch((e) => { console.error('DOCS DEMO FAILED:', e && e.stack ? e.stack : e); process.exit(1); });
