/*!
 * CSP lockdown probe (run as a fresh child process by feature.test.cjs).
 *
 * Global Function and eval are replaced with immediately-throwing functions
 * BEFORE the CSP runtime entry is required. The probe then JSON-parses the
 * precompiled artifact, restores it from JSON and renders it through the CSP
 * entry. A successful run proves the Node CSP entry performs no dynamic code
 * generation (any new Function / eval would throw CSP_FUNCTION_DENIED /
 * CSP_EVAL_DENIED and crash the process).
 *
 * Usage: node task_support/csp_lock_probe.cjs <artifact.json> <result.json>
 */
'use strict';

const fs = require('node:fs');
const path = require('node:path');

// Install the CSP lockdown before loading any template runtime entry.
global.Function = function CspLockedFunction() {
	throw new Error('CSP_FUNCTION_DENIED');
};
global.eval = function CspLockedEval() {
	throw new Error('CSP_EVAL_DENIED');
};

const repoRoot = path.join(__dirname, '..');
const csp = require(path.join(repoRoot, 'csp', 'jsrender-csp.js'));
const fixtures = require(path.join(__dirname, 'fixtures.cjs'));

const artifactPath = process.argv[2];
const resultPath = process.argv[3];
if (!artifactPath || !resultPath) {
	console.error('usage: csp_lock_probe.cjs <artifact.json> <result.json>');
	process.exit(2);
}

const events = [];
fixtures.registerResources(csp.jsr, events);

const artifact = JSON.parse(fs.readFileSync(artifactPath, 'utf8')); // JSON restoration
const runtime = csp.loadArtifact(artifact);

const lock = fixtures.LOCK_SCENARIO;
// Render the main locked scenario with its bundled partial available in the
// same artifact bundle.
const out = runtime.render(lock.name, lock.data);

fs.writeFileSync(resultPath, JSON.stringify({ out: out, events: events }, null, 2));
console.log('CSP_LOCK_PROBE_OK');
