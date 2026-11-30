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
  {glyph: font.glyphs.get(2), paletteIndex: 0},
  {glyph: font.glyphs.get(3), paletteIndex: 0xffff}
]);
const saved=JSON.stringify(font.tables);
const fills=[];const ctx={fillStyle:'original',beginPath(){},moveTo(){},lineTo(){},closePath(){},fill(){fills.push(this.fillStyle);},stroke(){}};
const glyph=font.glyphs.get(1);
glyph.draw(ctx,0,0,100,{drawLayers:true,usePalette:0,paletteOverrides:{0:'#0000FFFF'},foreground:'#00FF00'},font);
assert.equal(fills.length,2);
const normalize=c=>String(c).replace(/\s/g,'').toLowerCase();
assert.ok(['#00ff00','#00ff00ff','rgba(0,255,0,1)','rgb(0,255,0)'].includes(normalize(fills[1])),JSON.stringify(fills));
assert.ok(['#0000ff','#0000ffff','rgba(0,0,255,1)','rgb(0,0,255)'].includes(normalize(fills[0])),JSON.stringify(fills));
assert.equal(JSON.stringify(font.tables),saved);
const count=fills.length;
assert.throws(()=>glyph.draw(ctx,0,0,100,{drawLayers:true,usePalette:0,paletteOverrides:{99:'#FFFFFF'}},font));
assert.equal(fills.length,count);
console.log('FIXED_PROBE_OK per-draw palette');

fills.length=0;font.draw(ctx,"A",0,0,100,{drawLayers:true,usePalette:0,paletteOverrides:{0:"#0000FFFF"},foreground:"#00FF00"});assert.equal(fills.length,2);assert.ok(["#00ff00","#00ff00ff","rgba(0,255,0,1)","rgb(0,255,0)"].includes(normalize(fills[1])));
