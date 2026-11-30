import assert from 'node:assert/strict';
import { Font, Glyph, Path } from '../src/opentype.mjs';

function triangle(offset) {
  const path = new Path();
  path.moveTo(offset, 0);
  path.lineTo(offset + 100, 0);
  path.lineTo(offset + 50, 100);
  path.close();
  return path;
}
const glyphs = [
  new Glyph({name: '.notdef', advanceWidth: 100, path: new Path()}),
  new Glyph({index: 1, name: 'A', unicode: 65, advanceWidth: 300, path: triangle(0)}),
  new Glyph({index: 2, name: 'layer1', advanceWidth: 300, path: triangle(100)}),
  new Glyph({index: 3, name: 'layer2', advanceWidth: 300, path: triangle(200)})
];
const font = new Font({
  familyName: 'LocalTriangles', styleName: 'Regular', unitsPerEm: 1000,
  ascender: 800, descender: -200, glyphs
});
font.palettes.ensureCPAL(['#ff0000ff']);
font.layers.add(1, [
  {glyph: font.glyphs.get(2), paletteIndex: 0xffff},
  {glyph: font.glyphs.get(3), paletteIndex: 0}
]);
const opt = { drawLayers: true, usePalette: 0, fill: '#097a21' };
const path = font.glyphs.get(1).getPath(0, 0, 100, opt, font);
assert.equal(path._layers.length, 2);
assert.equal(path._layers[0].fill, opt.fill);
assert.notEqual(path._layers[1].fill, opt.fill);
assert.equal(path._layers[0].commands[0].x, 10);
assert.equal(path._layers[1].commands[0].x, 20);
console.log('COLR_BASELINE layers and foreground');
