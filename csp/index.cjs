/*!
 * Node CSP runtime entry for JsRender.
 *
 *   const csp = require('./csp/index.cjs');
 *   const artifact = csp.precompile('Hello {{>name}}', { name: 'hello' });
 *   // ... ship artifact as versioned JSON ...
 *   const html = csp.render(JSON.parse(JSON.stringify(artifact)), { name: '<A>' });
 *
 * The same core file (csp/jsrender-csp.js) is the browser <script> entry;
 * both expose the identical API surface (precompile / compileBundle /
 * validateArtifact / load / render / createCsp).
 */

'use strict';

var core = require('./jsrender-csp.js');
var jsrender = require('../jsrender-node.js');

var api = core.createCsp(jsrender);

// Re-export the pure offline-compiler / validator surface so the Node entry
// and the browser global (window.JsRenderCSP) export the same capabilities.
api.core = core;
api.compileMarkup = core.compileMarkup;
api.compileProgram = core.compileProgram;
api.compileBundle = core.compileBundle;
api.precompile = core.precompile;
api.validateArtifact = core.validateArtifact;
api.CspCompileError = core.CspCompileError;
api.CspValidationError = core.CspValidationError;
api.FORMAT = core.FORMAT;
api.VERSION = core.VERSION;
api.OP = core.OP;

// Also expose the CSP API on the legacy JsRender namespace, so
// require('jsrender').csp works for Node consumers.
jsrender.csp = api;

module.exports = api;
module.exports.core = core;
module.exports.jsrender = jsrender;
