const assert = require('node:assert/strict');
const PHP = require('../src');
const tree = PHP.parseCode('<?php function report($x) { return 7 === $x; }', 'generated.php', {ast:{withPositions:true}});
const expr = tree.children[0].body.children[0].expr;
assert.equal(expr.kind,'bin');
assert.equal(expr.type,'===');
assert.ok(expr.loc && expr.left.loc && expr.right.loc);
console.log('php-parser preserved comparison operator and source locations');
