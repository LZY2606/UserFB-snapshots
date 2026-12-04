/* Builds build/squire-raw.js by concatenating the source files in load order.
 * Usage: node build.js
 * This is a minimal, dependency-free build used by the demo page.
 */

const fs = require( 'node:fs' );
const path = require( 'node:path' );

const files = [
    'intro', 'Constants', 'TreeWalker', 'Node', 'Range', 'KeyHandlers',
    'Clean', 'Clipboard', 'Editor', 'exports', 'outro'
];

const sourceDir = path.join( __dirname, 'source' );
const outputDir = path.join( __dirname, 'build' );

const output = files.map( function ( name ) {
    return fs.readFileSync(
        path.join( sourceDir, name + '.js' ), 'utf8' );
}).join( '\n' );

fs.mkdirSync( outputDir, { recursive: true } );
fs.writeFileSync( path.join( outputDir, 'squire-raw.js' ), output );
console.log( 'Wrote build/squire-raw.js (' + output.length + ' bytes)' );
