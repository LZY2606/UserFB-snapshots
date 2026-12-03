const assert = require('node:assert/strict');
const ejs = require('../index.js');
assert.equal(ejs.render('hello <%= name %>', {name:'<x>'}), 'hello &lt;x&gt;');
console.log('EJS_SOURCE_BASELINE_OK');
assert.throws(() => ejs.render('<% var x="%>"; %><%= x %>'), SyntaxError);
console.log('EJS_DELIMITER_GAP_REPRODUCED');
