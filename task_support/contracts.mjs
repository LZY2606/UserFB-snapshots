/**
 * Contract tests for the linkify-element cross-inline-node mode.
 *
 * Run with:
 *   node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs
 *
 * The suite exercises the real package source
 * (packages/linkify-element/src/linkify-element.mjs, with linkifyjs aliased
 * to its source by task_support/loader.mjs) against a real DOM implementation
 * (linkedom, installed under task_support/node_modules). The very same suite
 * also runs in real Chromium via task_support/browser-contracts/contracts.html
 * and task_support/browser.mjs.
 *
 * The default export receives the counting node:assert/strict proxy and the
 * check() helper from run-contracts.mjs; every assertion is counted there.
 */
import { parseHTML } from 'linkedom';
import linkifyElement, { linkifyElementCross } from '../packages/linkify-element/src/linkify-element.mjs';
import { runContractSuite } from './browser-contracts/suite.mjs';

/**
 * Build an independent document for one fixture HTML string.
 * @param {string} html
 * @returns {Document}
 */
function createDoc(html) {
	const { document: doc } = parseHTML(
		'<!DOCTYPE html><html><head><meta charset="utf-8"></head><body>' + html + '</body></html>',
	);
	return doc;
}

export default async function contracts({ assert, check }) {
	await runContractSuite({
		assert,
		check,
		createDoc,
		api: { linkifyElement, linkifyElementCross },
	});
}
