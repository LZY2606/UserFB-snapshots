// Regression for per-draw CPAL palette overrides / foreground colors.
//
// The same locally constructed COLRv0/CPAL font instance is shared by two
// recording canvas adapters (the "original" and "high-contrast" canvases) and
// redrawn alternately through both Glyph.draw() and Font.draw(). Every actual
// behavior assertion goes through task_support/taskcheck.mjs's check(); the
// node:test runner records the suites and taskcheck records the assertions.
//
// Run directly:  node task_support/regression.test.mjs
// Via the gate:  bash task_support/check.sh

import { test } from 'node:test';
import { Font, Glyph, Path, parse } from '../src/opentype.mjs';
import { check } from './taskcheck.mjs';

const FOREGROUND_SENTINEL = 0xFFFF;

// ---------------------------------------------------------------------------
// Local color font (constructed in-repo, no binary fixture needed)
// ---------------------------------------------------------------------------

function trianglePath(offset) {
    const path = new Path();
    path.moveTo(offset, 0);
    path.lineTo(offset + 100, 0);
    path.lineTo(offset + 50, 100);
    path.close();
    return path;
}

function buildSharedFont() {
    const glyphs = [
        new Glyph({ name: '.notdef', index: 0, advanceWidth: 100, path: new Path() }),
        // 'A' is the COLRv0 base glyph (index 1). Its own outline is unused
        // while its layer records are rendered.
        new Glyph({ index: 1, name: 'A', unicode: 65, advanceWidth: 300, path: trianglePath(0) }),
        // Layer outlines: triangle origins at font units 100/200/300/400/500,
        // which scale to canvas x = 10/20/30/40/50 at fontSize 100 (scale 0.1).
        new Glyph({ index: 2, name: 'layer-slot0', advanceWidth: 300, path: trianglePath(100) }),
        new Glyph({ index: 3, name: 'layer-foreground', advanceWidth: 300, path: trianglePath(200) }),
        new Glyph({ index: 4, name: 'layer-slot2', advanceWidth: 300, path: trianglePath(300) }),
        // 'B' is a plain outline glyph with no COLR record; it is used as the
        // first glyph of atomicity test strings.
        new Glyph({ index: 5, name: 'B', unicode: 66, advanceWidth: 300, path: trianglePath(400) }),
        // 'C' is another COLR base glyph whose sentinel layer comes first,
        // mirroring the task_support/baseline.mjs layer ordering.
        new Glyph({ index: 6, name: 'C', unicode: 67, advanceWidth: 300, path: trianglePath(500) })
    ];

    const font = new Font({
        familyName: 'LocalDualTheme',
        styleName: 'Regular',
        unitsPerEm: 1000,
        ascender: 800,
        descender: -200,
        glyphs
    });

    // Palette 0 (the "original" theme): red / green / blue, three slots.
    font.palettes.ensureCPAL(['#e53935', '#43a047', '#1e88e5']);
    // Palette 1 (a built-in alternate palette): near-black / white / yellow.
    font.palettes.add(['#212121', '#ffffff', '#fdd835']);

    // Glyph A layer order: slot 0, the 0xFFFF foreground sentinel, slot 2.
    font.layers.add(1, [
        { glyph: font.glyphs.get(2), paletteIndex: 0 },
        { glyph: font.glyphs.get(3), paletteIndex: FOREGROUND_SENTINEL },
        { glyph: font.glyphs.get(4), paletteIndex: 2 }
    ]);

    // Glyph C layer order: foreground sentinel first, then slot 0.
    font.layers.add(6, [
        { glyph: font.glyphs.get(3), paletteIndex: FOREGROUND_SENTINEL },
        { glyph: font.glyphs.get(2), paletteIndex: 0 }
    ]);

    return font;
}

const font = buildSharedFont();
const glyphA = font.glyphs.get(1);
const glyphB = font.glyphs.get(5);
const glyphC = font.glyphs.get(6);

const ORIGINAL_PALETTE_0 = ['#e53935ff', '#43a047ff', '#1e88e5ff'];
const ORIGINAL_PALETTE_1 = ['#212121ff', '#ffffffff', '#fdd835ff'];

// Pristine snapshots taken before any drawing: per-draw overrides must never
// mutate tables, glyph paths or serialized font data.
const tablesSnapshot = JSON.stringify(font.tables);
const pathSnapshots = [];
for (let i = 0; i < font.glyphs.length; i += 1) {
    pathSnapshots.push(JSON.stringify(font.glyphs.get(i).path.commands));
}
const pathDataBSnapshot = glyphB.toPathData();

// ---------------------------------------------------------------------------
// Recording Canvas adapter: records path commands and fill colors.
// ---------------------------------------------------------------------------

class RecordingCanvas {
    constructor() {
        this.calls = [];
        this.fillRecords = [];
        this._fillStyle = 'initial-fill-style';
        this._currentPath = null;
    }

    beginPath() {
        this._currentPath = [];
        this.calls.push({ method: 'beginPath' });
    }

    moveTo(x, y) {
        this._currentPath.push({ type: 'M', x, y });
        this.calls.push({ method: 'moveTo', args: [x, y] });
    }

    lineTo(x, y) {
        this._currentPath.push({ type: 'L', x, y });
        this.calls.push({ method: 'lineTo', args: [x, y] });
    }

    quadraticCurveTo(x1, y1, x, y) {
        this._currentPath.push({ type: 'Q', x1, y1, x, y });
        this.calls.push({ method: 'quadraticCurveTo', args: [x1, y1, x, y] });
    }

    bezierCurveTo(x1, y1, x2, y2, x, y) {
        this._currentPath.push({ type: 'C', x1, y1, x2, y2, x, y });
        this.calls.push({ method: 'bezierCurveTo', args: [x1, y1, x2, y2, x, y] });
    }

    closePath() {
        this.calls.push({ method: 'closePath' });
    }

    set fillStyle(value) {
        this._fillStyle = value;
        this.calls.push({ method: 'fillStyle', value });
    }

    get fillStyle() {
        return this._fillStyle;
    }

    fill() {
        this.fillRecords.push({
            fill: this._fillStyle,
            commands: this._currentPath ? this._currentPath.slice() : []
        });
        this.calls.push({ method: 'fill' });
    }

    stroke() {
        this.calls.push({ method: 'stroke' });
    }
}

const normalizeColor = (color) => String(color).replace(/\s+/g, '').toLowerCase();

function checkFill(record, expectedNormalized, label) {
    const actual = normalizeColor(record.fill);
    check(actual === expectedNormalized,
        `${label}: fill ${JSON.stringify(record.fill)} (normalized ${actual}) !== ${expectedNormalized}`);
}

function checkFirstMoveX(record, expectedX, label) {
    const move = record.commands.find((cmd) => cmd.type === 'M');
    check(Boolean(move), `${label}: recorded path has no moveTo`);
    check(move && move.x === expectedX,
        `${label}: first move x ${move && move.x} !== ${expectedX} (layer order/geometry changed)`);
}

function expectDrawError(label, fn, messagePattern) {
    let error = null;
    try {
        fn();
    } catch (e) {
        error = e;
    }
    check(error instanceof Error, `${label}: expected the draw call to throw`);
    if (messagePattern && error) {
        check(messagePattern.test(error.message),
            `${label}: error message ${JSON.stringify(error.message)} does not match ${messagePattern}`);
    }
    return error;
}

function assertNoCanvasWrites(canvas, label) {
    check(canvas.calls.length === 0,
        `${label}: expected zero canvas calls after invalid draw, got ${canvas.calls.length}: ${JSON.stringify(canvas.calls.slice(0, 5))}`);
    check(canvas.fillRecords.length === 0,
        `${label}: expected zero fills after invalid draw, got ${canvas.fillRecords.length}`);
}

// ---------------------------------------------------------------------------
// Fixture sanity
// ---------------------------------------------------------------------------

test('local fixture exposes two CPAL palettes and the expected COLR layer order', () => {
    const palettes = font.palettes.getAll();
    check(palettes.length === 2, `expected 2 palettes, got ${palettes.length}`);
    check(palettes[0].length === 3 && palettes[1].length === 3, 'both palettes have 3 slots');
    check(JSON.stringify(palettes[0]) === JSON.stringify(ORIGINAL_PALETTE_0), 'palette 0 keeps the constructed original colors');
    check(JSON.stringify(palettes[1]) === JSON.stringify(ORIGINAL_PALETTE_1), 'palette 1 keeps the constructed alternate colors');

    const layersA = glyphA.getLayers(font);
    check(layersA.length === 3, `glyph A has 3 layers, got ${layersA.length}`);
    check(layersA.map((layer) => layer.paletteIndex).join(',') === '0,65535,2',
        'glyph A layer palette indices are [0, 0xFFFF, 2] in COLR record order');
    check(layersA[0].glyph.index === 2 && layersA[1].glyph.index === 3 && layersA[2].glyph.index === 4,
        'glyph A layer glyph ids are [2, 3, 4]');

    const layersB = glyphB.getLayers(font);
    check(layersB.length === 0, 'glyph B is a plain outline with no COLR layers');

    const layersC = glyphC.getLayers(font);
    check(layersC.length === 2 && layersC.map((layer) => layer.paletteIndex).join(',') === '65535,0',
        'glyph C layer palette indices are [0xFFFF, 0] (sentinel first)');
});

// ---------------------------------------------------------------------------
// Two canvases, one shared Font, alternating original / high-contrast redraws
// ---------------------------------------------------------------------------

test('two canvases alternately show original and overridden themes on the shared Font', () => {
    const canvasOriginal = new RecordingCanvas();
    const canvasHC = new RecordingCanvas();

    const originalOptions = { drawLayers: true, usePalette: 0 };
    const highContrastOptions = {
        drawLayers: true,
        usePalette: 0,
        foreground: '#FFE600',                 // sentinel layer -> high-contrast yellow
        paletteOverrides: { 0: '#000000', 2: '#FFFFFF' } // slot 0 black, slot 2 white
    };

    // Interleave Font.batch text draws and direct Glyph.draw calls.
    font.draw(canvasOriginal, 'A', 0, 0, 100, originalOptions);          // original #1 (Font)
    font.draw(canvasHC, 'A', 0, 0, 100, highContrastOptions);            // HC #1 (Font)
    glyphA.draw(canvasOriginal, 0, 0, 100, originalOptions, font);       // original #2 (Glyph)
    glyphA.draw(canvasHC, 0, 0, 100, highContrastOptions, font);         // HC #2 (Glyph)
    font.draw(canvasOriginal, 'A', 0, 0, 100, originalOptions);          // original #3 (Font)
    glyphA.draw(canvasHC, 0, 0, 100, highContrastOptions, font);          // HC #3 (Glyph)

    check(canvasOriginal.fillRecords.length === 9,
        `original canvas recorded 3 batches x 3 layers = 9 fills, got ${canvasOriginal.fillRecords.length}`);
    check(canvasHC.fillRecords.length === 9,
        `HC canvas recorded 3 batches x 3 layers = 9 fills, got ${canvasHC.fillRecords.length}`);

    // Original theme: palette 0 slot colors, with the historical sentinel
    // fallback preserved when no per-call foreground is supplied. Layer order
    // is pinned by the scaled first-move x coordinates 10 / 20 / 30.
    const originalExpectedFills = [
        'rgba(229,57,53,1)',   // slot 0 = #e53935
        'rgba(229,57,53,1)',   // 0xFFFF sentinel, legacy fill hand-off (unchanged behavior)
        'rgba(30,136,229,1)'   // slot 2 = #1e88e5
    ];
    const originalExpectedX = [10, 20, 30];
    for (let batch = 0; batch < 3; batch += 1) {
        for (let layer = 0; layer < 3; layer += 1) {
            const record = canvasOriginal.fillRecords[batch * 3 + layer];
            checkFill(record, originalExpectedFills[layer], `original batch ${batch + 1} layer ${layer + 1}`);
            checkFirstMoveX(record, originalExpectedX[layer], `original batch ${batch + 1} layer ${layer + 1}`);
        }
    }

    // High-contrast theme: overridden slots plus the explicit foreground on the
    // 0xFFFF sentinel, in the same COLR layer order.
    const hcExpectedFills = [
        'rgba(0,0,0,1)',       // slot 0 override #000000
        'rgba(255,230,0,1)',   // sentinel -> foreground #FFE600
        'rgba(255,255,255,1)'  // slot 2 override #FFFFFF
    ];
    for (let batch = 0; batch < 3; batch += 1) {
        for (let layer = 0; layer < 3; layer += 1) {
            const record = canvasHC.fillRecords[batch * 3 + layer];
            checkFill(record, hcExpectedFills[layer], `HC batch ${batch + 1} layer ${layer + 1}`);
            checkFirstMoveX(record, originalExpectedX[layer], `HC batch ${batch + 1} layer ${layer + 1}`);
        }
    }

    // Every redraw of a theme reproduces the same records (no sticky per-call
    // state on the shared Font or on the adapter).
    for (let layer = 0; layer < 3; layer += 1) {
        check(JSON.stringify(canvasOriginal.fillRecords[layer]) ===
              JSON.stringify(canvasOriginal.fillRecords[3 + layer]) &&
              JSON.stringify(canvasOriginal.fillRecords[3 + layer]) ===
              JSON.stringify(canvasOriginal.fillRecords[6 + layer]),
            `original canvas layer ${layer} is stable across alternating redraws`);
        check(JSON.stringify(canvasHC.fillRecords[layer]) ===
              JSON.stringify(canvasHC.fillRecords[3 + layer]) &&
              JSON.stringify(canvasHC.fillRecords[3 + layer]) ===
              JSON.stringify(canvasHC.fillRecords[6 + layer]),
            `HC canvas layer ${layer} is stable across alternating redraws`);
    }

    // A fresh original draw after all the override draws must still use the
    // untouched font palette: the override never leaked onto the Font.
    const after = new RecordingCanvas();
    font.draw(after, 'A', 0, 0, 100, originalOptions);
    check(after.fillRecords.length === 3, 'post-alternation original draw still emits 3 layers');
    checkFill(after.fillRecords[0], 'rgba(229,57,53,1)', 'post-alternation original slot 0');
    checkFill(after.fillRecords[2], 'rgba(30,136,229,1)', 'post-alternation original slot 2');
});

test('sentinel-first glyph keeps the legacy fill fallback and uses foreground when given', () => {
    // Baseline-style ordering (sentinel first) with the legacy options.fill.
    const legacy = new RecordingCanvas();
    glyphC.draw(legacy, 0, 0, 100, { drawLayers: true, usePalette: 0, fill: '#112233' }, font);
    check(legacy.fillRecords.length === 2, 'glyph C emits 2 layers');
    checkFill(legacy.fillRecords[0], '#112233', 'leading 0xFFFF sentinel uses the call fill (legacy)');
    checkFirstMoveX(legacy.fillRecords[0], 20, 'glyph C sentinel layer geometry (offset 200)');
    checkFill(legacy.fillRecords[1], 'rgba(229,57,53,1)', 'glyph C slot 0 uses palette 0 red');
    checkFirstMoveX(legacy.fillRecords[1], 10, 'glyph C slot 0 layer geometry (offset 100)');

    // The new foreground option replaces the sentinel color for the same call.
    const themed = new RecordingCanvas();
    glyphC.draw(themed, 0, 0, 100, {
        drawLayers: true,
        usePalette: 0,
        foreground: '#00FF00',
        paletteOverrides: { 0: '#0000FF' }
    }, font);
    checkFill(themed.fillRecords[0], 'rgba(0,255,0,1)', 'glyph C sentinel uses this call foreground #00FF00');
    checkFill(themed.fillRecords[1], 'rgba(0,0,255,1)', 'glyph C slot 0 uses override #0000FF');
});

test('supports explicit transparent and alpha colors via #RRGGBBAA', () => {
    const ctx = new RecordingCanvas();
    glyphA.draw(ctx, 0, 0, 100, {
        drawLayers: true,
        usePalette: 0,
        foreground: '#00FF00',
        paletteOverrides: { 2: '#FF000000' } // RR=FF GG=00 BB=00 AA=00 -> explicit transparent
    }, font);

    check(ctx.fillRecords.length === 3, 'transparent scenario emits 3 layers');
    checkFill(ctx.fillRecords[1], 'rgba(0,255,0,1)', 'sentinel foreground is opaque green');
    check(ctx.fillRecords[2].fill === 'rgba(255, 0, 0, 0)',
        `#FF000000 must resolve to rgba(255, 0, 0, 0), got ${ctx.fillRecords[2].fill}`);
    checkFill(ctx.fillRecords[2], 'rgba(255,0,0,0)', 'overridden slot 2 is explicitly transparent');

    const semi = new RecordingCanvas();
    font.draw(semi, 'A', 0, 0, 100, {
        drawLayers: true,
        usePalette: 0,
        paletteOverrides: { 0: '#0000FF80' } // 50% alpha blue
    });
    checkFill(semi.fillRecords[0], 'rgba(0,0,255,0.502)', '#0000FF80 alpha is honored');
    // The unoverridden sentinel keeps the historical fallback chain.
    check(semi.fillRecords[1].fill !== undefined, 'sentinel layer still gets a fill');
});

test('usePalette selects another palette and omitted slots keep that palette', () => {
    // Palette 1 without overrides.
    const p1 = new RecordingCanvas();
    font.draw(p1, 'A', 0, 0, 100, { drawLayers: true, usePalette: 1 });
    check(p1.fillRecords.length === 3, 'palette 1 draw emits 3 layers');
    checkFill(p1.fillRecords[0], 'rgba(33,33,33,1)', 'palette 1 slot 0 = #212121');
    checkFill(p1.fillRecords[2], 'rgba(253,216,53,1)', 'palette 1 slot 2 = #fdd835');

    // Override only slot 0; slot 2 must fall through to selected palette 1,
    // and the sentinel uses the call foreground.
    const partial = new RecordingCanvas();
    font.draw(partial, 'A', 0, 0, 100, {
        drawLayers: true,
        usePalette: 1,
        foreground: '#0000FF',
        paletteOverrides: { 0: '#00FF00' }
    });
    checkFill(partial.fillRecords[0], 'rgba(0,255,0,1)', 'overridden palette-1 slot 0 is green');
    checkFill(partial.fillRecords[1], 'rgba(0,0,255,1)', 'sentinel uses foreground blue');
    checkFill(partial.fillRecords[2], 'rgba(253,216,53,1)', 'non-overridden slot 2 keeps palette 1 yellow');
});

test('invalid numbers and colors fail before the first canvas write', () => {
    const noopCtx = () => new RecordingCanvas();

    // The prompt's key case: text whose FIRST glyph is a plain outline ('B'),
    // followed by the color glyph 'A', with an invalid palette number.
    let ctx = noopCtx();
    expectDrawError('Font.draw "BA" with usePalette 99', () => {
        font.draw(ctx, 'BA', 0, 0, 100, { drawLayers: true, usePalette: 99 });
    }, /Palette number 99 does not exist/);
    assertNoCanvasWrites(ctx, 'Font.draw "BA" usePalette 99');

    ctx = noopCtx();
    expectDrawError('Font.draw "BA" with negative usePalette', () => {
        font.draw(ctx, 'BA', 0, 0, 100, { drawLayers: true, usePalette: -1 });
    }, /usePalette/);
    assertNoCanvasWrites(ctx, 'Font.draw "BA" usePalette -1');

    // Text consisting only of a plain outline glyph with an out-of-range slot key.
    ctx = noopCtx();
    expectDrawError('Font.draw "B" with override slot 99', () => {
        font.draw(ctx, 'B', 0, 0, 100, { drawLayers: true, paletteOverrides: { 99: '#FFFFFF' } });
    }, /Palette slot number 99 does not exist/);
    assertNoCanvasWrites(ctx, 'Font.draw "B" slot 99');

    // Direct Glyph.draw on a plain outline glyph with an invalid override color.
    ctx = noopCtx();
    expectDrawError('plain Glyph.draw with named color', () => {
        glyphB.draw(ctx, 0, 0, 100, { paletteOverrides: { 0: 'red' } }, font);
    }, /Invalid paletteOverrides\[0\]/);
    assertNoCanvasWrites(ctx, 'plain Glyph.draw bad override color');

    // Strict color grammar: only #RRGGBB / #RRGGBBAA.
    const badColors = ['#fff', '#0000', '#FF00000', '#GG0000', 'red', '#12345', 123456, null];
    for (const bad of badColors) {
        ctx = noopCtx();
        expectDrawError(`Glyph.draw foreground=${JSON.stringify(bad)}`, () => {
            glyphA.draw(ctx, 0, 0, 100, { foreground: bad }, font);
        }, /Invalid foreground/);
        assertNoCanvasWrites(ctx, `foreground ${JSON.stringify(bad)}`);

        ctx = noopCtx();
        expectDrawError(`Font.draw override color=${JSON.stringify(bad)}`, () => {
            font.draw(ctx, 'A', 0, 0, 100, { paletteOverrides: { 0: bad } });
        }, /Invalid paletteOverrides\[0\]/);
        assertNoCanvasWrites(ctx, `override color ${JSON.stringify(bad)}`);
    }

    // Invalid slot keys / override container shape.
    const badOverrides = [
        { '-1': '#FFFFFF' },
        { 'abc': '#FFFFFF' },
        { '1.5': '#FFFFFF' },
        { 3: '#FFFFFF' },          // 3 slots: valid keys are 0..2
        { 0: '#FFF' },             // shorthand hex is not accepted
        { 0: '#0000' },            // 4-digit shorthand is not accepted
        { 0: '#0000000' },         // 7 hex digits
        { 0: 12345 }               // non-string color
    ];
    for (const overrides of badOverrides) {
        ctx = noopCtx();
        expectDrawError(`Glyph.draw paletteOverrides=${JSON.stringify(overrides)}`, () => {
            glyphA.draw(ctx, 0, 0, 100, { paletteOverrides: overrides }, font);
        });
        assertNoCanvasWrites(ctx, `paletteOverrides ${JSON.stringify(overrides)}`);
    }

    ctx = noopCtx();
    expectDrawError('paletteOverrides as a string', () => {
        glyphA.draw(ctx, 0, 0, 100, { paletteOverrides: 'not-an-object' }, font);
    });
    assertNoCanvasWrites(ctx, 'paletteOverrides string');

    // A valid call after every rejected call still renders correctly: failures
    // did not leave partial drawing or poisoned the shared font/recorder state.
    const recovered = new RecordingCanvas();
    font.draw(recovered, 'A', 0, 0, 100, {
        drawLayers: true,
        usePalette: 0,
        foreground: '#00FF00',
        paletteOverrides: { 0: '#0000FF' }
    });
    check(recovered.fillRecords.length === 3, 'valid draw after error matrix still emits 3 layers');
    checkFill(recovered.fillRecords[1], 'rgba(0,255,0,1)', 'post-error foreground still works');
});

test('plain outline glyphs and pure geometry queries keep their original behavior', () => {
    // Direct draw of the plain 'B' glyph: one outline fill at scaled x = 40.
    const ctx = new RecordingCanvas();
    glyphB.draw(ctx, 0, 0, 100, { drawLayers: true }, font);
    check(ctx.fillRecords.length === 1, 'plain glyph draws exactly one fill');
    check(ctx.fillRecords[0].fill === 'black', `plain outline keeps its Path fill (got ${ctx.fillRecords[0].fill})`);
    checkFirstMoveX(ctx.fillRecords[0], 40, 'plain glyph geometry uses its original outline (offset 400)');

    // Geometry query with layer options still returns the same commands/order;
    // only the per-layer fill colors are augmented.
    const path = glyphA.getPath(0, 0, 100, { drawLayers: true, usePalette: 0 }, font);
    check(Array.isArray(path._layers) && path._layers.length === 3, 'getPath returns 3 layers');
    check(path._layers.map((layer) => layer.commands[0].x).join(',') === '10,20,30',
        'layer geometry origins are unchanged [10, 20, 30]');

    const overriddenPath = glyphA.getPath(0, 0, 100, {
        drawLayers: true,
        usePalette: 0,
        foreground: '#FFE600',
        paletteOverrides: { 0: '#000000', 2: '#FFFFFF' }
    }, font);
    check(overriddenPath._layers.map((layer) => layer.commands[0].x).join(',') === '10,20,30',
        'override getPath keeps identical layer geometry');
    checkFill({ fill: overriddenPath._layers[1].fill }, 'rgba(255,230,0,1)', 'getPath layer carries the per-call foreground fill');
});

test('draws never mutate font tables, glyph paths or serialized font data', () => {
    check(JSON.stringify(font.tables) === tablesSnapshot, 'font.tables (CPAL/COLR and all other tables) are unchanged');

    for (let i = 0; i < pathSnapshots.length; i += 1) {
        check(JSON.stringify(font.glyphs.get(i).path.commands) === pathSnapshots[i],
            `glyph ${i} path commands were not modified by any draw`);
    }
    check(glyphB.toPathData() === pathDataBSnapshot, 'glyph B path serialization data is unchanged');

    // The palette manager still reports the original colors (overrides were
    // per-call only and never written into the CPAL table).
    check(JSON.stringify(font.palettes.getAll()[0]) === JSON.stringify(ORIGINAL_PALETTE_0),
        'CPAL palette 0 records are unchanged after all draws');
    check(JSON.stringify(font.palettes.getAll()[1]) === JSON.stringify(ORIGINAL_PALETTE_1),
        'CPAL palette 1 records are unchanged after all draws');

    // Font serialization still produces a parseable SFNT carrying the original
    // palettes and COLR records (including the 0xFFFF sentinel).
    const buffer = font.toArrayBuffer();
    check(buffer.byteLength > 0, 'font.toArrayBuffer() still serializes the font');
    const reparsed = parse(buffer);
    check(JSON.stringify(reparsed.palettes.getAll()[0]) === JSON.stringify(ORIGINAL_PALETTE_0),
        'serialized/reparsed palette 0 matches the original');
    check(JSON.stringify(reparsed.palettes.getAll()[1]) === JSON.stringify(ORIGINAL_PALETTE_1),
        'serialized/reparsed palette 1 matches the original');
    const reparsedA = reparsed.glyphs.get(1).getLayers(reparsed);
    check(reparsedA.map((layer) => layer.paletteIndex).join(',') === '0,65535,2',
        'serialized COLR records for glyph A preserve [0, 0xFFFF, 2]');
    const reparsedC = reparsed.glyphs.get(6).getLayers(reparsed);
    check(reparsedC.map((layer) => layer.paletteIndex).join(',') === '65535,0',
        'serialized COLR records for glyph C preserve [0xFFFF, 0]');
});
