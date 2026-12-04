const assert = require('node:assert/strict');
const {environment} = require('./terminal.cjs');
const env = environment();
try {
  const term = env.makeTerminal();
  term.write('abＡcd');
  assert.equal(term.lines[0][2][1], 'Ａ');
  assert.equal(term.lines[0][3][1], ' ');
  assert.equal(term.lines[0][4][1], 'c');
  assert.equal(term.x, 6);
  assert.equal(term.grabText(0,5,0,0), 'abＡcd');
  term.selectText(2,3,0,0);
  assert.equal(term.grabText(2,3,0,0), 'Ａ');
  assert.ok(term.element.textContent.includes('Ａ'));
  const normal = env.makeTerminal();
  normal.write('abc'); normal.write('X');
  assert.equal(normal.lines[0][3][1], 'X');
  if (require.main === module) {
    const frozen = env.makeTerminal();
    frozen.write('abc'); frozen.enterSelect(); frozen.write('X'); frozen.leaveSelect();
    assert.equal(frozen.lines[0][3][1], 'X');
    assert.equal(frozen.x, 4);
    const resize = env.makeTerminal({cols:6});
    resize.write('abＡcd'); resize.resize(3,4);
    assert.equal(resize.lines[0].length, 3);
    assert.equal(resize.lines[0][2][1], 'Ａ');
    assert.equal(resize.lines[1][0][1], ' ');
    console.log('SELECTION selection-mode write reaches live state; live resize crops rows');
  }
  console.log('BASELINE terminal: actual DOM render, fullwidth cell widths and selection copy PASS');
  console.log('SCOPE parser, buffer, DOM text; physical browser selection unverified');
} finally {env.close();}
