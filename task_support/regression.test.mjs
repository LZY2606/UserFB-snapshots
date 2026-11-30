// Per-draw CPAL palette overrides and COLR v0 foreground colors.
//
// Run with: node --test task_support/regression.test.mjs

import {test} from 'node:test';
import {check} from './taskcheck.mjs';
import {Font, Glyph, Path} from '../src/opentype.mjs';

// A locally built COLR v0 / CPAL font with two palettes and three color slots.
function buildFont() {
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
        // Color glyph, also mapped to 'A'.
        new Glyph({index: 1, name: 'A', unicode: 65, advanceWidth: 300, path: triangle(0)}),
        // Plain outline glyph, mapped to 'B'.
        new Glyph({index: 2, name: 'B', unicode: 66, advanceWidth: 300, path: triangle(300)}),
        new Glyph({index: 3, name: 'layer1', advanceWidth: 300, path: triangle(100)}),
        new Glyph({index: 4, name: 'layer2', advanceWidth: 300, path: triangle(200)}),
    ];
    const font = new Font({
        familyName: 'LocalPaletteFont', styleName: 'Regular', unitsPerEm: 1000,
        ascender: 800, descender: -200, glyphs,
    });
    font.palettes.add(['#112233ff', '#445566ff', '#778899ff']);
    font.palettes.add(['#aabbccff', '#ddeeff80', '#010203ff']);
    font.layers.add(1, [
        {glyph: font.glyphs.get(3), paletteIndex: 0},
        {glyph: font.glyphs.get(4), paletteIndex: 1},
        {glyph: font.glyphs.get(3), paletteIndex: 0xffff},
    ]);
    return font;
}

// Canvas stand-in that records every path command and fill, in order.
function makeCanvas() {
    const log = [];
    const state = {fillStyle: 'initial', strokeStyle: 'initial', lineWidth: 1};
    const record = name => (...args) => { log.push({kind: name, args}); };
    const ctx = {
        get fillStyle() { return state.fillStyle; },
        set fillStyle(value) { state.fillStyle = value; log.push({kind: 'fillStyle', value}); },
        get strokeStyle() { return state.strokeStyle; },
        set strokeStyle(value) { state.strokeStyle = value; log.push({kind: 'strokeStyle', value}); },
        get lineWidth() { return state.lineWidth; },
        set lineWidth(value) { state.lineWidth = value; log.push({kind: 'lineWidth', value}); },
        beginPath: record('beginPath'),
        moveTo: record('moveTo'),
        lineTo: record('lineTo'),
        bezierCurveTo: record('bezierCurveTo'),
        quadraticCurveTo: record('quadraticCurveTo'),
        closePath: record('closePath'),
        stroke: record('stroke'),
        fill() { log.push({kind: 'fill', fillStyle: state.fillStyle, args: []}); },
    };
    function reset() {
        log.length = 0;
    }
    function fills() {
        return log.filter(entry => entry.kind === 'fill').map(entry => entry.fillStyle);
    }
    function writes() {
        return log.filter(entry => entry.kind !== 'fillStyle' && entry.kind !== 'strokeStyle' && entry.kind !== 'lineWidth');
    }
    return {ctx, state, log, reset, fills, writes};
}

const GREEN = '#00ff00ff';
const BLUE = '#0000ffff';
// #FF000000 is opaque-red RGB with zero alpha: an explicit transparent override.
const TRANSPARENT_RED = '#ff000000';

test('draws original, overridden and original colors alternately on one shared font', () => {
    const font = buildFont();
    const canvas = makeCanvas();
    const glyph = font.glyphs.get(1);
    const options = {usePalette: 0, colorFormat: 'hexa'};

    // Original palette.
    glyph.draw(canvas.ctx, 0, 0, 100, options, font);
    check(JSON.stringify(canvas.fills()) === JSON.stringify(['#112233ff', '#445566ff', 'black']),
        'expected original palette fills, got ' + JSON.stringify(canvas.fills()));
    check(canvas.fills().length === 3, 'expected one fill per layer');

    // Overrides: slot 0 overridden, slot 1 overridden to explicit transparent, sentinel uses foreground.
    canvas.reset();
    glyph.draw(canvas.ctx, 0, 0, 100, {
        usePalette: 0,
        colorFormat: 'hexa',
        paletteOverrides: {0: '#0000FFFF', 1: '#FF000000'},
        foreground: '#00FF00',
    }, font);
    check(JSON.stringify(canvas.fills()) === JSON.stringify([BLUE, TRANSPARENT_RED, GREEN]),
        'expected overridden fills, got ' + JSON.stringify(canvas.fills()));

    // Back to the original; nothing leaked into the shared font.
    canvas.reset();
    glyph.draw(canvas.ctx, 0, 0, 100, options, font);
    check(JSON.stringify(canvas.fills()) === JSON.stringify(['#112233ff', '#445566ff', 'black']),
        'expected original palette again, got ' + JSON.stringify(canvas.fills()));

    // A different palette index still applies, with only the listed override.
    canvas.reset();
    glyph.draw(canvas.ctx, 0, 0, 100, {
        usePalette: 1, colorFormat: 'hexa', paletteOverrides: {1: '#0000FFFF'},
    }, font);
    check(JSON.stringify(canvas.fills()) === JSON.stringify(['#aabbccff', BLUE, 'black']),
        'expected palette 1 with single override, got ' + JSON.stringify(canvas.fills()));
});

test('foreground only changes the 0xFFFF sentinel layer, not reserved or ordinary slots', () => {
    const font = buildFont();
    const canvas = makeCanvas();

    font.glyphs.get(1).draw(canvas.ctx, 0, 0, 100, {
        usePalette: 0, colorFormat: 'hexa', foreground: '#123456',
    }, font);
    check(JSON.stringify(canvas.fills()) === JSON.stringify(['#112233ff', '#445566ff', '#123456ff']),
        'expected foreground only on sentinel layer, got ' + JSON.stringify(canvas.fills()));

    // Explicit `fill` is still the fallback when no per-draw foreground is given.
    canvas.reset();
    font.glyphs.get(1).draw(canvas.ctx, 0, 0, 100, {
        usePalette: 0, colorFormat: 'hexa', fill: '#abcdef',
    }, font);
    check(canvas.fills()[2] === '#abcdef', 'expected fill fallback for sentinel, got ' + canvas.fills()[2]);

    // An override on slot 0 does not shadow the sentinel.
    canvas.reset();
    font.glyphs.get(1).draw(canvas.ctx, 0, 0, 100, {
        usePalette: 0, colorFormat: 'hexa', paletteOverrides: {0: '#ff00ff'}, foreground: '#00ff00',
    }, font);
    check(canvas.fills()[0] === '#ff00ffff' && canvas.fills()[2] === GREEN,
        'expected slot override and sentinel foreground independently, got ' + JSON.stringify(canvas.fills()));
});

test('layer order and outline geometry are preserved', () => {
    const font = buildFont();
    const plain = font.glyphs.get(1).getPath(0, 0, 100, {usePalette: 0}, font);
    const plainOverrides = font.glyphs.get(1).getPath(0, 0, 100, {
        usePalette: 0, colorFormat: 'hexa', paletteOverrides: {0: '#0000FF'}, foreground: '#00FF00',
    }, font);

    check(plain._layers.length === 3 && plainOverrides._layers.length === 3, 'expected three layers');
    for (let i = 0; i < plain._layers.length; i += 1) {
        check(JSON.stringify(plain._layers[i].commands) === JSON.stringify(plainOverrides._layers[i].commands),
            'layer ' + i + ' geometry changed by overrides');
    }
    check(plainOverrides._layers[0].commands[0].x === 10, 'expected first layer at x offset 10');
    check(plainOverrides._layers[1].commands[0].x === 20, 'expected second layer at x offset 20');
    check(plainOverrides._layers[2].commands[0].x === 10, 'expected sentinel layer at x offset 10');

    // Pure geometry queries are unchanged.
    const firstLayerBox = plainOverrides._layers[0].getBoundingBox();
    check(firstLayerBox.x1 === 10 && firstLayerBox.x2 === 20,
        'unexpected layer bounding box ' + JSON.stringify(firstLayerBox));
    check(plainOverrides._layers[0].fill === BLUE, 'expected layer fill to be the override');
    check(plainOverrides._layers[2].fill === GREEN, 'expected sentinel layer fill to be the foreground');
});

test('invalid options throw before the first canvas write, even for an outline-only first glyph', () => {
    const font = buildFont();
    const canvas = makeCanvas();
    const colorGlyph = font.glyphs.get(1);
    const bad = [
        {paletteOverrides: {0: '#FFF'}},
        {paletteOverrides: {0: 'red'}},
        {paletteOverrides: {0: '#FF00'}},
        {paletteOverrides: {0: '#GGGGGG'}},
        {paletteOverrides: {0: 123}},
        {paletteOverrides: {0: null}},
        {paletteOverrides: {'-1': '#0000FF'}},
        {paletteOverrides: {'1.5': '#0000FF'}},
        {paletteOverrides: {' 0': '#0000FF'}},
        {paletteOverrides: {'': '#0000FF'}},
        {paletteOverrides: {3: '#0000FF'}},
        {paletteOverrides: {99: '#FFFFFF'}},
        {paletteOverrides: null},
        {paletteOverrides: []},
        {usePalette: 2},
        {usePalette: -1},
        {usePalette: 0.5},
        {foreground: '#12345'},
        {foreground: 'blue'},
        {foreground: null},
    ];
    for (const overrides of bad) {
        canvas.reset();
        let threw = false;
        try {
            colorGlyph.draw(canvas.ctx, 0, 0, 100, Object.assign({usePalette: 0, colorFormat: 'hexa'}, overrides), font);
        } catch (e) {
            threw = true;
        }
        check(threw, 'expected an error for ' + JSON.stringify(overrides));
        check(canvas.log.length === 0, 'expected no canvas writes for ' + JSON.stringify(overrides) + ', got ' + JSON.stringify(canvas.log));
    }

    // Text whose first glyph is an ordinary outline must not be partially drawn either.
    // 'BA' starts with glyph 2 (no COLR layers) and then hits color glyph 1.
    for (const overrides of bad) {
        canvas.reset();
        let threw = false;
        try {
            font.draw(canvas.ctx, 'BA', 0, 0, 100, Object.assign({usePalette: 0, colorFormat: 'hexa', kerning: false}, overrides));
        } catch (e) {
            threw = true;
        }
        check(threw, 'expected an error for text with ' + JSON.stringify(overrides));
        check(canvas.log.length === 0, 'expected no canvas writes for text with ' + JSON.stringify(overrides) + ', got ' + JSON.stringify(canvas.log));
    }

    // A valid call on the same canvas still draws the color glyph afterwards (the mixed
    // outline part of this text is a pre-existing Path.draw behavior, not exercised here).
    canvas.reset();
    font.draw(canvas.ctx, 'BA', 0, 0, 100, {
        usePalette: 0, colorFormat: 'hexa', paletteOverrides: {0: '#0000FFFF'}, foreground: '#00FF00', kerning: false,
    });
    check(canvas.fills().join('|') === [BLUE, '#445566ff', GREEN].join('|'),
        'expected overridden color layers after recovery, got ' + JSON.stringify(canvas.fills()));
});

test('alternating glyph and text draws do not alter canvas state, font tables or glyph paths', () => {
    const font = buildFont();
    const canvas = makeCanvas();
    const colorGlyph = font.glyphs.get(1);
    const outlineGlyph = font.glyphs.get(2);

    const tablesBefore = JSON.stringify(font.tables);
    const glyphPathsBefore = font.glyphs.length;
    const pathBefore = JSON.stringify(colorGlyph.path.commands);
    const outlineBefore = JSON.stringify(outlineGlyph.path.commands);
    const serializedBefore = Buffer.from(font.toArrayBuffer());

    colorGlyph.draw(canvas.ctx, 0, 0, 100, {usePalette: 0, colorFormat: 'hexa'}, font);
    const stateAfterOriginal = JSON.stringify(canvas.state);

    canvas.reset();
    colorGlyph.draw(canvas.ctx, 0, 0, 100, {
        usePalette: 1, colorFormat: 'hexa',
        paletteOverrides: {0: '#0000FFFF', 1: '#FF000000'}, foreground: '#00FF00',
    }, font);
    font.draw(canvas.ctx, 'AB', 0, 0, 100, {
        usePalette: 1, colorFormat: 'hexa', paletteOverrides: {1: '#00FFFFFF'}, foreground: '#FFFFFF', kerning: false,
    });
    colorGlyph.draw(canvas.ctx, 0, 0, 100, {usePalette: 0, colorFormat: 'hexa'}, font);

    check(JSON.stringify(font.tables) === tablesBefore, 'font tables were mutated by a draw');
    check(font.glyphs.length === glyphPathsBefore, 'glyph set was mutated by a draw');
    check(JSON.stringify(colorGlyph.path.commands) === pathBefore, 'color glyph path was mutated by a draw');
    check(JSON.stringify(outlineGlyph.path.commands) === outlineBefore, 'outline glyph path was mutated by a draw');
    check(Buffer.from(font.toArrayBuffer()).equals(serializedBefore), 'font serialization changed after draws');

    // A trailing identical draw must reproduce the same final canvas state regardless of
    // what happened in between; override colors do not linger on the shared context.
    check(JSON.stringify(canvas.state) === stateAfterOriginal,
        'canvas state differs between identical draws: ' + JSON.stringify(canvas.state) + ' vs ' + stateAfterOriginal);
});
