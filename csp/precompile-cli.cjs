#!/usr/bin/env node
/*!
 * Offline precompile CLI for the JsRender CSP bytecode entry.
 *
 * Produces a versioned, JSON-round-trippable bytecode artifact that the page
 * loads with JsRenderCsp.loadArtifact(...). The page runtime never uses
 * eval / Function / script insertion.
 *
 * Usage:
 *   # Bundle from a JSON manifest:
 *   node csp/precompile-cli.cjs manifest.json -o csp-artifact.json
 *
 *   manifest.json:
 *   {
 *     "entry": "main",                 // optional template name/id
 *     "templates": {
 *       "main": "<h1>{{:title}}</h1>",
 *       "partial": "@./partials/partial.html"   // "@path" reads a file
 *     }
 *   }
 *
 *   # Single markup file:
 *   node csp/precompile-cli.cjs --file template.html --name main -o artifact.json
 *
 * Without -o the artifact JSON is written to stdout.
 *
 * The CLI runs the offline compiler only; it does not register or execute
 * helpers/tags (those are provided by the page runtime through JsRender's
 * normal registries). Unsupported expression/tag syntax fails with a template
 * position error and a non-zero exit code.
 */
'use strict';

const fs = require('node:fs');
const path = require('node:path');
const csp = require('./index.js');

function usage() {
	process.stderr.write(
		'Usage:\n' +
		'  node csp/precompile-cli.cjs <manifest.json> [-o out.json]\n' +
		'  node csp/precompile-cli.cjs --file <markup> [--name <name>] [-o out.json]\n'
	);
}

function readMaybeFile(value, baseDir) {
	if (typeof value === 'string' && value.charAt(0) === '@') {
		const file = path.resolve(baseDir, value.slice(1));
		return fs.readFileSync(file, 'utf8');
	}
	return value;
}

function main(argv) {
	let outFile = null;
	let manifestPath = null;
	let fileMode = null;
	let name = 'main';

	for (let i = 0; i < argv.length; i++) {
		const arg = argv[i];
		if (arg === '-o' || arg === '--output') { outFile = argv[++i]; }
		else if (arg === '--file') { fileMode = argv[++i]; }
		else if (arg === '--name') { name = argv[++i] || name; }
		else if (arg === '-h' || arg === '--help') { usage(); return 0; }
		else if (!arg.startsWith('-')) { manifestPath = arg; }
		else { process.stderr.write('Unknown argument: ' + arg + '\n'); usage(); return 2; }
	}

	let artifact;
	if (fileMode) {
		const markup = fs.readFileSync(path.resolve(fileMode), 'utf8');
		artifact = csp.precompile(markup, { name: name });
	} else if (manifestPath) {
		const manifest = JSON.parse(fs.readFileSync(path.resolve(manifestPath), 'utf8'));
		if (!manifest || typeof manifest !== 'object' || !manifest.templates) {
			process.stderr.write('Manifest must be a JSON object with a "templates" map.\n');
			return 2;
		}
		const baseDir = path.dirname(path.resolve(manifestPath));
		const templates = {};
		Object.keys(manifest.templates).forEach((key) => {
			templates[key] = readMaybeFile(manifest.templates[key], baseDir);
		});
		artifact = csp.precompileBundle(templates, { entry: manifest.entry });
	} else {
		usage();
		return 2;
	}

	csp.validateArtifact(artifact);
	const json = JSON.stringify(artifact, null, 2);
	if (outFile) {
		fs.writeFileSync(path.resolve(outFile), json + '\n', 'utf8');
		process.stderr.write('Wrote CSP bytecode artifact: ' + outFile +
			' (format ' + artifact.format + ' v' + artifact.version + ', ' +
			artifact.programs.length + ' programs)\n');
	} else {
		process.stdout.write(json + '\n');
	}
	return 0;
}

try {
	process.exitCode = main(process.argv.slice(2));
} catch (e) {
	process.stderr.write(String(e && e.message || e) + '\n');
	process.exitCode = 1;
}
