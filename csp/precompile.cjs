#!/usr/bin/env node
/*!
 * Offline precompile entry for JsRender CSP artifacts.
 *
 * Produces a versioned, JSON-round-trippable bytecode artifact that the CSP
 * runtime (csp/index.cjs in Node, csp/jsrender-csp.js in the browser) can
 * load and execute without eval / Function / script insertion.
 *
 * Examples:
 *   # Single markup file -> artifact with template name "main"
 *   node csp/precompile.cjs --name main templates/main.html -o build/main.json
 *
 *   # Markup on stdin
 *   cat main.html | node csp/precompile.cjs --name main > main.json
 *
 *   # Manifest: JSON file mapping template names to markup strings,
 *   # or { "templates": { name: markup } } / [{ "name": ..., "markup": ... }]
 *   node csp/precompile.cjs --manifest templates.manifest.json -o artifact.json
 *
 *   # Positional name=path pairs (name defaults to the file basename)
 *   node csp/precompile.cjs streetTmpl=templates/street.html addressTmpl=templates/address.html
 *
 * The compiler runs fully offline and never touches the JsRender runtime or
 * any dynamic code generation.
 */

'use strict';

var fs = require('fs');
var path = require('path');
var core = require('./jsrender-csp.js');

function readFileUtf8(file) {
	return fs.readFileSync(file, 'utf8');
}

function readStdin() {
	try {
		return fs.readFileSync(0, 'utf8');
	} catch (e) {
		return '';
	}
}

function artifactFromManifest(manifest) {
	if (manifest && manifest.f === core.FORMAT && manifest.v === core.VERSION) {
		return manifest; // already an artifact
	}
	if (Array.isArray(manifest)) {
		return core.compileBundle(manifest);
	}
	if (manifest && typeof manifest === 'object') {
		if (manifest.templates && (Array.isArray(manifest.templates) || typeof manifest.templates === 'object')) {
			return core.compileBundle(manifest.templates);
		}
		// { name: markup } map
		return core.compileBundle(manifest);
	}
	throw new Error('Unrecognized manifest format');
}

function parseArgs(argv) {
	var opts = { positional: [] };
	for (var i = 0; i < argv.length; i++) {
		var a = argv[i];
		if (a === '--name' || a === '-n') { opts.name = argv[++i]; }
		else if (a === '--out' || a === '-o') { opts.out = argv[++i]; }
		else if (a === '--manifest' || a === '-m') { opts.manifest = argv[++i]; }
		else if (a === '--pretty') { opts.pretty = true; }
		else if (a === '--help' || a === '-h') { opts.help = true; }
		else { opts.positional.push(a); }
	}
	return opts;
}

function main(argv) {
	var opts = parseArgs(argv.slice(2));
	if (opts.help) {
		process.stdout.write(
			'Usage: node csp/precompile.cjs [--name NAME] [--out FILE] [--pretty]'
			+ ' [--manifest FILE | name=file ... | markup-file]\n'
		);
		return 0;
	}

	var artifact;

	if (opts.manifest) {
		var manifest = JSON.parse(readFileUtf8(path.resolve(opts.manifest)));
		artifact = artifactFromManifest(manifest);
	} else if (opts.positional.length) {
		var map = {};
		opts.positional.forEach(function (arg) {
			var eq = arg.indexOf('=');
			if (eq >= 0) {
				var name = arg.slice(0, eq);
				var file = arg.slice(eq + 1);
				map[name] = readFileUtf8(path.resolve(file));
			} else {
				var f = arg;
				var base = path.basename(f).replace(/\.(html?|tmpl|jsr)$/i, '');
				map[opts.name || base] = readFileUtf8(path.resolve(f));
			}
		});
		artifact = core.compileBundle(map);
	} else {
		// Markup from stdin (or empty)
		var markup = readStdin();
		artifact = core.precompile(markup, { name: opts.name || 'template' });
	}

	var json = JSON.stringify(artifact, null, opts.pretty ? 2 : 0);
	if (opts.out) {
		fs.writeFileSync(path.resolve(opts.out), json, 'utf8');
		process.stderr.write('JsRender CSP artifact written: ' + opts.out
			+ ' (' + Object.keys(artifact.t).length + ' template(s), version ' + artifact.v + ')\n');
	} else {
		process.stdout.write(json + '\n');
	}
	return 0;
}

if (require.main === module) {
	try {
		process.exit(main(process.argv));
	} catch (e) {
		process.stderr.write((e && e.stack || e) + '\n');
		process.exit(1);
	}
}

module.exports = {
	core: core,
	compileMarkup: core.compileMarkup,
	compileBundle: core.compileBundle,
	precompile: core.precompile,
	artifactFromManifest: artifactFromManifest,
	main: main
};
