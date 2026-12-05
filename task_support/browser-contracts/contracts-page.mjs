// Real-Chromium runner for the shared contract suite.
// Driven by: node task_support/browser.mjs task_support/browser-contracts/contracts.html CONTRACTS_BROWSER_OK
import linkifyElement, { linkifyElementCross } from 'linkify-element';
import { runContractSuite } from './suite.mjs';

const MARKER = 'CONTRACTS_BROWSER_OK';
const resultEl = document.getElementById('result');

let count = 0;
const failures = [];

// Minimal counting assert with the subset used by suite.mjs.
const assert = {
	ok(condition, message) {
		count += 1;
		if (!condition) {
			failures.push(message || 'assert.ok failed');
		}
	},
	strictEqual(actual, expected, message) {
		count += 1;
		if (!Object.is(actual, expected)) {
			failures.push(`${message || 'strictEqual'} :: expected=${String(expected)} actual=${String(actual)}`);
		}
	},
};

const check = (condition, message) => assert.ok(condition, message);

// Each case gets an independent DOM document (DOMParser documents have no
// browsing context; the suite's click helper falls back to window.Event).
const createDoc = (html) =>
	new DOMParser().parseFromString(
		'<!DOCTYPE html><html><head><meta charset="utf-8"></head><body>' + html + '</body></html>',
		'text/html',
	);

try {
	await runContractSuite({
		assert,
		check,
		createDoc,
		api: { linkifyElement, linkifyElementCross },
	});

	if (failures.length > 0) {
		resultEl.className = 'fail';
		resultEl.textContent = `CONTRACTS_BROWSER_FAIL:${count} ${failures.slice(0, 8).join(' || ')}`;
		document.title = `CONTRACTS_BROWSER_FAIL (${failures.length} failures)`;
	} else {
		resultEl.className = 'ok';
		resultEl.textContent = `${MARKER}:${count}`;
		document.title = `${MARKER}:${count}`;
	}
} catch (error) {
	resultEl.className = 'fail';
	resultEl.textContent = `CONTRACTS_BROWSER_ERROR:${count} ${(error && error.stack) || error}`;
	document.title = 'CONTRACTS_BROWSER_ERROR';
}
