// Regression tests for lexically-aware script tag scanning and
// include-aware error diagnostics in lib/ejs.js.
//
// Run with: node task_support/feature.test.cjs

const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const ejs = require('../index.js');

let passed = 0;
const failures = [];

function test(name, fn) {
  try {
    fn();
    passed++;
    console.log('ok - ' + name);
  } catch (err) {
    failures.push({ name, err });
    console.log('FAIL - ' + name);
    console.log(String(err && err.stack || err).split('\n').map(l => '    ' + l).join('\n'));
  }
}

// ---------------------------------------------------------------------
// Lexical scanning of script tag bodies (plain string rendering)
// ---------------------------------------------------------------------

test('close delimiter inside a double-quoted string', () => {
  assert.equal(ejs.render('<% var x="%>"; %><%- x %>'), '%>');
});

test('close delimiter inside a single-quoted string', () => {
  assert.equal(ejs.render("<% var x='%>'; %><%- x %>"), '%>');
});

test('escaped quote does not end the string early', () => {
  assert.equal(ejs.render('<% var x = "a\\"%>b"; %><%- x %>'), 'a"%>b');
  assert.equal(ejs.render("<% var x = 'a\\'%>b'; %><%- x %>"), "a'%>b");
});

test('close delimiter inside a line comment', () => {
  assert.equal(ejs.render('<% // %> not the end\n var y = 1; %><%= y %>'), '1');
});

test('block comment spanning lines and containing delimiters', () => {
  const out = ejs.render('<% /* first %> line\n second %> line\n third */ var z = 2; %><%= z %>');
  assert.equal(out, '2');
});

test('unterminated block comment is reported', () => {
  assert.throws(() => ejs.render('<% /* never closed'), /Unterminated block comment/);
});

test('regex literal containing the close delimiter', () => {
  assert.equal(ejs.render('<% var re = /%>/; %><%- re.source %>'), '%>');
});

test('regex with escapes and character class next to division', () => {
  const out = ejs.render('<% var a = 8 / 2, re = /x\\/%>[/]/; %><%= a %>|<%- re.source %>');
  assert.equal(out, '4|x\\/%>[/]');
});

test('division is still treated as code around regexes', () => {
  assert.equal(ejs.render('<%= 20 / 4 %>'), '5');
  assert.equal(ejs.render('<% var q = 20 / 4; %><%= q / 2 %>'), '2.5');
  assert.equal(ejs.render('<% if (a / b > 1) { %>D<% } %>', { a: 8, b: 2 }), 'D');
  // regex after an operator, division after an identifier
  assert.equal(ejs.render('<% var n = 6 / 2, r = /ab/; %><%= n %>|<%= r.source %>'), '3|ab');
});

test('regex after a keyword', () => {
  assert.equal(ejs.render('<% var f = function(){ return /x%>/; }; %><%- f().source %>'), 'x%>');
});

test('template literal containing tag characters', () => {
  assert.equal(ejs.render('<% var s = `a %> b`; %><%- s %>'), 'a %> b');
  assert.equal(ejs.render('<% var s = `a <% b`; %><%- s %>'), 'a <% b');
});

test('nested template literals with ${} interpolation', () => {
  const out = ejs.render('<% var s = `a %> ${ `<% ${1+1}` } b`; %><%- s %>');
  assert.equal(out, 'a %> <% 2 b');
});

test('braces inside template interpolation do not end the scan', () => {
  assert.equal(ejs.render('<% var s = `v=${ ({a: 42}).a }`; %><%= s %>'), 'v=42');
});

test('escaped backtick and escaped ${ inside template literal', () => {
  assert.equal(ejs.render('<% var s = `a\\`%>b \\${ not code }`; %><%- s %>'), 'a`%>b ${ not code }');
});

test('division after a template literal', () => {
  assert.equal(ejs.render('<%= `abcd`.length / 2 %>'), '2');
});

test('custom open/close delimiters use the same scanner', () => {
  assert.equal(ejs.render('<? var x="?>"; ?><?= x ?>', { open: '<?', close: '?>' }), '?&gt;');
  assert.equal(ejs.render('<? var x="%>"; ?><?- x ?>', { open: '<?', close: '?>' }), '%>');
});

// ---------------------------------------------------------------------
// Diagnostics: unclosed tags, unterminated strings, syntax errors
// ---------------------------------------------------------------------

test('unclosed tag reports 1-based line:col and source line', () => {
  let err;
  try { ejs.render('hello <% var x = 1', {}); } catch (e) { err = e; }
  assert.ok(err, 'expected an error');
  assert.match(err.message, /ejs:1:7/);
  assert.match(err.message, /Could not find matching close tag "%>"/);
  assert.match(err.message, />> 1\| hello <% var x = 1/);
});

test('unterminated string reports position without executing code', () => {
  let err;
  try { ejs.render('line one\n<% var s = "abc %>', {}); } catch (e) { err = e; }
  assert.ok(err, 'expected an error');
  assert.match(err.message, /ejs:2:12/);
  assert.match(err.message, /Unterminated string literal/);
  assert.match(err.message, />> 2\| <% var s = "abc %>/);
});

test('unterminated template literal is reported', () => {
  assert.throws(() => ejs.render('<% var s = `abc %>'), /Unterminated template literal/);
});

test('compile-time syntax error reports file, line:col and source line', () => {
  let err;
  try { ejs.compile('<% var x = ; %>', { filename: 'tmpl.ejs' }); } catch (e) { err = e; }
  assert.ok(err, 'expected an error');
  assert.equal(err.name, 'SyntaxError');
  assert.match(err.message, /tmpl\.ejs:1:12/);
  assert.match(err.message, />> 1\| <% var x = ; %>/);
});

test('runtime error reports file, line and source line', () => {
  let err;
  try { ejs.render('line1\n<%= foo.bar %>', { filename: 'rt.ejs' }); } catch (e) { err = e; }
  assert.ok(err, 'expected an error');
  assert.match(err.message, /rt\.ejs:2/);
  assert.match(err.message, />> 2\| <%= foo\.bar %>/);
  assert.match(err.message, /foo is not defined/);
});

// ---------------------------------------------------------------------
// Existing output behavior stays compatible
// ---------------------------------------------------------------------

test('escaped and raw output tags', () => {
  assert.equal(ejs.render('<%= "<b>" %>'), '&lt;b&gt;');
  assert.equal(ejs.render('<%- "<b>" %>'), '<b>');
});

test('-%> consumes the following newline', () => {
  assert.equal(ejs.render('<% var x = 1 -%>\n<%= x %>'), '1');
});

test('literal <%% tag', () => {
  assert.equal(ejs.render('<%%= x %>'), '<%= x %>');
});

test('compileDebug=false renders identically', () => {
  assert.equal(ejs.render('<%= a %>|<% if (a) { %>Y<% } %>', { compileDebug: false, a: 1 }), '1|Y');
});

test('filters still work', () => {
  assert.equal(ejs.render('<%=: name | upcase %>', { name: 'ab' }), 'AB');
});

// ---------------------------------------------------------------------
// Includes across files (normal rendering and renderFile share the
// same scanning and position data)
// ---------------------------------------------------------------------

const tmpBase = process.env.EJS_TEST_TMP || os.tmpdir();
fs.mkdirSync(tmpBase, { recursive: true });
const tmpRoot = fs.mkdtempSync(path.join(tmpBase, 'ejs-feature-'));
const sub = path.join(tmpRoot, 'sub');
fs.mkdirSync(sub, { recursive: true });

function write(rel, src) {
  const p = path.join(tmpRoot, rel);
  fs.mkdirSync(path.dirname(p), { recursive: true });
  fs.writeFileSync(p, src);
  return p;
}

// normal nested include chain
write('inner.ejs', 'INNER <%= 1 + 1 %>');  // note: no trailing newline
write('mid.ejs', 'M[<% include inner %>]');
const outerOk = write('outer.ejs', 'O<% include sub/../mid %>');

// child with a syntax error, included two levels deep
const bad = write('sub/bad.ejs', 'bad line1\n<% var x = ; %>\nbad line3');
write('mid2.ejs', 'm1\n<% include sub/bad %>\nm3');
const outer2 = write('outer2.ejs', 'o1\no2\n<% include mid2 %>');

// child with a runtime error
const rtChild = write('rtchild.ejs', 'c1\n<%= nope.deep %>');
const rtOuter = write('rtouter.ejs', 'r1\n<% include rtchild %>');

// child with an unterminated string
const unterm = write('unterm.ejs', 'u1\n<% var s = "abc %>');
const untermOuter = write('unterm-outer.ejs', 'x\n<% include unterm %>');

// child with an unclosed tag
const unclosed = write('unclosed.ejs', 'k1\n<% var q = 1');
const unclosedOuter = write('unclosed-outer.ejs', 'k\n<% include unclosed %>');

// child whose script contains the close delimiter in a string
write('tricky.ejs', '<% var x = "%>"; %>T<%- x %>');
const trickyOuter = write('tricky-outer.ejs', 'A<% include tricky %>Z');

test('nested include renders through renderFile', () => {
  let result;
  ejs.renderFile(outerOk, {}, (err, str) => {
    assert.ifError(err);
    result = str;
  });
  assert.equal(result, 'OM[INNER 2]');
});

test('include renders through string render with filename', () => {
  const out = ejs.render(fs.readFileSync(outerOk, 'utf8'), { filename: outerOk });
  assert.equal(out, 'OM[INNER 2]');
});

test('include of a template with a delimiter inside a string', () => {
  const out = ejs.render(fs.readFileSync(trickyOuter, 'utf8'), { filename: trickyOuter });
  assert.equal(out, 'AT%>Z');
});

test('child syntax error reports the child file, not the parent', () => {
  let err;
  ejs.renderFile(outer2, {}, (e) => { err = e; });
  assert.ok(err, 'expected an error');
  assert.equal(err.name, 'SyntaxError');
  // actual error location: bad.ejs line 2, column 12
  assert.match(err.message, new RegExp(escapeRe(bad) + ':2:12'));
  assert.match(err.message, />> 2\| <% var x = ; %>/);
  // include path from outermost to innermost
  const m = err.message.match(/Include path:\n([\s\S]*)$/);
  assert.ok(m, 'expected an include path');
  const frames = m[1].trim().split('\n').map(l => l.trim());
  assert.deepEqual(frames, [outer2 + ':3', path.join(tmpRoot, 'mid2.ejs') + ':2']);
  // parent line numbers must not leak into the child location
  assert.ok(!err.message.startsWith(outer2), 'child error must not be attributed to the parent');
});

test('child runtime error carries child position and include path', () => {
  let err;
  ejs.renderFile(rtOuter, {}, (e) => { err = e; });
  assert.ok(err, 'expected an error');
  assert.match(err.message, new RegExp(escapeRe(rtChild) + ':2'));
  assert.match(err.message, />> 2\| <%= nope\.deep %>/);
  assert.match(err.message, /nope is not defined/);
  assert.match(err.message, new RegExp('Include path:\\n    ' + escapeRe(rtOuter) + ':2'));
});

test('child unterminated string reports child file and include path', () => {
  let err;
  ejs.renderFile(untermOuter, {}, (e) => { err = e; });
  assert.ok(err, 'expected an error');
  assert.match(err.message, new RegExp(escapeRe(unterm) + ':2:12'));
  assert.match(err.message, /Unterminated string literal/);
  assert.match(err.message, new RegExp('Include path:\\n    ' + escapeRe(untermOuter) + ':2'));
});

test('child unclosed tag reports child file and include path', () => {
  let err;
  ejs.renderFile(unclosedOuter, {}, (e) => { err = e; });
  assert.ok(err, 'expected an error');
  assert.match(err.message, new RegExp(escapeRe(unclosed) + ':2:1'));
  assert.match(err.message, /Could not find matching close tag "%>"/);
  assert.match(err.message, new RegExp('Include path:\\n    ' + escapeRe(unclosedOuter) + ':2'));
});

test('include works with compileDebug=false', () => {
  const out = ejs.render('<% include inner %>', { filename: outerOk, compileDebug: false });
  assert.equal(out, 'INNER 2');
});

function escapeRe(s) {
  return s.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
}

// ---------------------------------------------------------------------

fs.rmSync(tmpRoot, { recursive: true, force: true });

console.log('\n' + passed + ' passed, ' + failures.length + ' failed');
if (failures.length) {
  process.exitCode = 1;
} else {
  console.log('EJS_FEATURE_TESTS_OK');
}
