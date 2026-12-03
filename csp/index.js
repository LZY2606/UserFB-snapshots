/*!
 * Node entry for the JsRender CSP bytecode feature.
 *
 *   const csp = require('./csp');                 // -> csp/index.js -> jsrender-csp.js
 *   const csp = require('./csp/jsrender-csp.js'); // same module, explicit
 *
 * The same file (csp/jsrender-csp.js) is also the browser <script> entry:
 * load jsrender.js first, then csp/jsrender-csp.js; it publishes
 * window.JsRenderCsp with the identical API.
 */
'use strict';
module.exports = require('./jsrender-csp.js');
