import assert from 'node:assert/strict';
import { writeFileSync, readFileSync, rmSync } from 'node:fs';
import { join } from 'node:path';
import { tmpdir } from 'node:os';
import { compile, updateStyles, decompile } from '../src/index.js';
import { checked } from '../task_support/check.mjs';
import { compiled, decompiled, compiled2, decompiled2 } from './fixtures/decompiler.js';
import { text as upstreamText } from './fixtures/index.js';

// ---------------------------------------------------------------------------
// Shared fixtures. Backslashes are doubled in these template literals so the
// runtime ASS strings contain the usual single `\` tag prefixes.
// ---------------------------------------------------------------------------

// The exact example from the task: Default 20 / Alt 30, A inherits Default,
// B carries an explicit \fs20 (equal to the old Default size), C resets to
// Alt and uses a relative \fs+2. Event MarginL=10 is explicit and equal to
// the Default margin; MarginR/MarginV are 0 (inherit).
const FLAGSHIP_ASS = `[Script Info]
PlayResX: 640
PlayResY: 360
[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, MarginL, MarginR, MarginV
Style: Default,Arial,20,&H00FFFFFF,10,10,10
Style: Alt,Arial,30,&H000000FF,20,20,20
[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:01.00,0:00:03.00,Default,,10,0,0,,A{\\fs20}B{\\rAlt\\fs+2}C
`;

// Relative chain: two \fs+5 steps, an absolute \fs40 that cuts the dependency,
// then \fs-5. With Default=20 the hand projections are 30, 45, 40, 20.
const CHAIN_ASS = `[Script Info]
PlayResX: 640
PlayResY: 360
[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, MarginL, MarginR, MarginV
Style: Default,Arial,20,&H00FFFFFF,10,10,10
[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:01.00,0:00:03.00,Default,,0,0,0,,{\\fs+5}P{\\fs+5}Q{\\fs40}R{\\fs-5}S
`;

// Colour / alpha independence and the empty \c reset. Default primary is
// white with alpha 00; the patch turns it into &H4000FF00 (AA=40, BBGGRR=00FF00).
const COLOR_ASS = `[Script Info]
PlayResX: 640
PlayResY: 360
[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, MarginL, MarginR, MarginV
Style: Default,Arial,20,&H00FFFFFF,10,10,10
[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:01.00,0:00:03.00,Default,,0,0,0,,Plain{\\1c&HFFFFFF&}SameC{\\1a&H00&}SameA{\\1c&H0000FF&\\1a&H80&}Both{\\c}ResetC
`;

// Named reset, bare reset and an unknown reset name (falls back to the
// dialogue style Default).
const RESET_ASS = `[Script Info]
PlayResX: 640
PlayResY: 360
[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, MarginL, MarginR, MarginV
Style: Default,Arial,20,&H00FFFFFF,10,10,10
Style: Alt,Arial,30,&H000000FF,20,20,20
[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:01.00,0:00:03.00,Default,,0,0,0,,D0{\\rAlt\\fs+2}Named{\\r}Bare{\\rGhost\\fs-5}Unknown
`;

// A bare \r after explicit colour/alpha overrides clears both and re-roots
// the next slice at the dialogue style.
const RESET_ALPHA_ASS = `[Script Info]
PlayResX: 640
PlayResY: 360
[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, MarginL, MarginR, MarginV
Style: Default,Arial,20,&H00FFFFFF,10,10,10
[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:01.00,0:00:03.00,Default,,0,0,0,,{\\1a&H80&\\1c&H0000FF&}A{\\r}B
`;

// Every event margin is explicitly 10, exactly equal to the style margins.
const MARGIN_EXPLICIT_ASS = `[Script Info]
PlayResX: 640
PlayResY: 360
[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, MarginL, MarginR, MarginV
Style: Default,Arial,20,&H00FFFFFF,10,10,10
[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:01.00,0:00:03.00,Default,,10,10,10,,M
`;

const MARGIN_INHERIT_ASS = MARGIN_EXPLICIT_ASS.replace('Default,,10,10,10,,M', 'Default,,0,0,0,,M');

// The exact input shape used by task_support/baseline.mjs (tagged first
// fragment, legacy flattening).
const BASELINE_ASS = `[Script Info]
PlayResX: 640
PlayResY: 360
[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, MarginL, MarginR, MarginV
Style: Default,Arial,20,&H00FFFFFF,10,10,10
Style: Alt,Arial,30,&H000000FF,20,20,20
[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:01.00,0:00:03.00,Default,,10,0,0,,{\\fs+2}A{\\fs20}B
`;

// Position, move, fade/karaoke and drawing each get their own dialogue line:
// the compiler only projects \move when no \pos is present (pos wins).
const TAGS_ASS = `[Script Info]
PlayResX: 640
PlayResY: 360
[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, MarginL, MarginR, MarginV
Style: Default,Arial,20,&H00FFFFFF,10,10,10
[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:01.00,0:00:03.00,Default,,0,0,0,,{\\pos(100,200)}P
Dialogue: 0,0:00:01.00,0:00:03.00,Default,,0,0,0,,{\\move(0,0,50,60)}M
Dialogue: 0,0:00:01.00,0:00:03.00,Default,,0,0,0,,{\\fad(100,200)\\kf5}K
Dialogue: 0,0:00:01.00,0:00:03.00,Default,,0,0,0,,{\\p1}m 0 0 l 10 10
`;

const ANIM_ASS = TAGS_ASS.replace('{\\pos(100,200)}P', '{\\t(0,100,1,\\fs20)}A');

const flatFragments = (doc) => doc.dialogues.flatMap((dia) => dia.slices.flatMap((slice) => slice.fragments));
const fsRows = (doc) => flatFragments(doc).map((f) => [f.text, f.tag.fs]);
const projRows = (doc) => flatFragments(doc).map((f) => [f.text, f.tag.fs, f.tag.c1, f.tag.a1]);
const eventLine = (ass) => ass.split('\n').find((line) => line.startsWith('Dialogue:'));

// ---------------------------------------------------------------------------
// Group 1: defaults — option off is byte-for-byte the old behavior; the new
// option opts in; updateStyles guards and validates strictly.
// ---------------------------------------------------------------------------

checked('defaults', async ({ check }) => {
  // Without the option the document keeps the legacy shape: no marker and no
  // edit sources, and the legacy fs projection (C chains from B's baked 20).
  const legacy = compile(FLAGSHIP_ASS);
  check(legacy.editableStyles, undefined);
  check(Boolean(legacy.dialogues[0].slices[1].fragments[0].origin), false);
  check(fsRows(legacy), [
    ['A', undefined],
    ['B', 20],
    ['C', 24],
  ]);
  const legacyAss = decompile(legacy);
  check(eventLine(legacyAss), 'Dialogue: 0,0:00:01.00,0:00:03.00,Default,,0000,0000,0000,,A{\\fs20}B{\\rAlt\\fs24}C');

  // Old objects without edit sources are rejected with a clear error.
  assert.throws(() => updateStyles(legacy, {}), /no editable style sources/);
  assert.throws(() => updateStyles({}, {}), /no editable style sources/);
  assert.throws(() => updateStyles(null, {}), /no editable style sources/);
  assert.throws(() => updateStyles('nope', {}), /no editable style sources/);

  // With the option every fragment gets the effective projected fields and a
  // JSON-copyable origin. Initial hand projection: C uses Alt 30 * 1.2 = 36.
  const doc = compile(FLAGSHIP_ASS, { editableStyles: true });
  check(doc.editableStyles, true);
  check(projRows(doc), [
    ['A', 20, 'FFFFFF', '00'],
    ['B', 20, 'FFFFFF', '00'],
    ['C', 36, '0000FF', '00'],
  ]);
  const roundTrippedDoc = JSON.parse(JSON.stringify(doc));
  check(roundTrippedDoc.editableStyles, true);
  check(roundTrippedDoc.dialogues[0].slices[1].fragments[0].origin.fs, [{ t: 'rel', d: 2 }]);

  // A valid patch returns a new document; the input stays untouched.
  const snap = JSON.stringify(doc);
  const out = updateStyles(doc, { Default: { Fontsize: 40 } });
  check(fsRows(out), [
    ['A', 40],
    ['B', 20],
    ['C', 36],
  ]);
  check(doc.styles.Default.style.Fontsize, 20);
  check(doc.dialogues[0].slices[0].fragments[0].tag.fs, 20);
  check(JSON.stringify(doc), snap);
  check(out !== doc, true);

  // Strict patch validation: unknown style, unknown field, bad values.
  const badPatches = [
    { Ghost: { Fontsize: 1 } },
    { Default: { Fontname: 'Arial' } },
    { Default: { Fontsize: 0 } },
    { Default: { Fontsize: -2 } },
    { Default: { Fontsize: Number.NaN } },
    { Default: { Fontsize: Number.POSITIVE_INFINITY } },
    { Default: { Fontsize: '40' } },
    { Default: { MarginL: -1 } },
    { Default: { MarginR: 1.5 } },
    { Default: { MarginV: '10' } },
    { Default: { PrimaryColour: '#FFFFFF' } },
    { Default: { PrimaryColour: '&HFFFFFF' } },
    { Default: { PrimaryColour: 'FFFFFF00' } },
  ];
  for (const changes of badPatches) {
    assert.throws(() => updateStyles(doc, changes), /updateStyles:/);
  }
  assert.throws(() => updateStyles(doc, null), /plain object/);
  assert.throws(() => updateStyles(doc, []), /plain object/);
  assert.throws(() => updateStyles(doc, { Default: null }), /patch for style/);

  // coverage: bad patch leaves the input and the changes object unchanged.
  const badChanges = { Default: { Fontsize: -3, MarginL: 1.5, PrimaryColour: 'nope' } };
  const changesSnap = JSON.stringify(badChanges);
  assert.throws(() => updateStyles(doc, badChanges), /updateStyles:/);
  check(JSON.stringify(doc), snap);
  check(JSON.stringify(badChanges), changesSnap);

  // A well-formed colour patch is accepted in both allowed spellings.
  const coloured = updateStyles(doc, { Default: { PrimaryColour: '&H80FF0000&' } });
  check([coloured.styles.Default.tag.a1, coloured.styles.Default.tag.c1], ['80', 'FF0000']);
  check(coloured.styles.Default.style.PrimaryColour, '&H80FF0000');
});

// ---------------------------------------------------------------------------
// Group 2: origins — provenance distinctions, resets, relative chains,
// independent colour/alpha, explicit equal margins.
// ---------------------------------------------------------------------------

checked('origins', async ({ check }) => {
  // coverage: same numeric value from different sources (inherit vs explicit)
  // plus the task's headline two-update example.
  const flagship = compile(FLAGSHIP_ASS, { editableStyles: true });
  const [fA, fB, fC] = flatFragments(flagship);
  check([fA.tag.fs, fA.origin.fs], [20, []]);
  check([fB.tag.fs, fB.origin.fs], [20, [{ t: 'abs', v: 20 }]]);
  check([fC.tag.fs, fC.origin.fs], [36, [{ t: 'rel', d: 2 }]]);

  const afterFirst = updateStyles(flagship, {
    Default: { Fontsize: 40 },
    Alt: { Fontsize: 50 },
  });
  check(fsRows(afterFirst), [
    ['A', 40], // inherited Default follows the new style size
    ['B', 20], // explicit \fs20 stays, even though it equalled the old style
    ['C', 60], // Alt base 50 * 1.2
  ]);
  const afterSecond = updateStyles(afterFirst, { Alt: { Fontsize: 25 } });
  check(fsRows(afterSecond), [
    ['A', 40],
    ['B', 20],
    ['C', 30], // recomputed from the saved rel dependency: 25 * 1.2
  ]);
  // Origins are preserved across updates (no baked-in multiplication).
  check(afterSecond.dialogues[0].slices[1].fragments[0].origin.fs, [{ t: 'rel', d: 2 }]);

  // coverage: two successive relative-font updates on a chained dependency.
  const chain = compile(CHAIN_ASS, { editableStyles: true });
  check(fsRows(chain), [
    ['P', 30], // 20 * 1.5
    ['Q', 45], // 30 * 1.5
    ['R', 40], // absolute \fs40 cuts the style dependency
    ['S', 20], // 40 * 0.5
  ]);
  const chain1 = updateStyles(chain, { Default: { Fontsize: 100 } });
  check(fsRows(chain1), [
    ['P', 150],
    ['Q', 225],
    ['R', 40],
    ['S', 20],
  ]);
  const chain2 = updateStyles(chain1, { Default: { Fontsize: 10 } });
  // Recomputed from the operation list and the new style: 10 -> 15 -> 22.5,
  // not 225 scaled again from the previous projection.
  check(fsRows(chain2), [
    ['P', 15],
    ['Q', 22.5],
    ['R', 40],
    ['S', 20],
  ]);
  check(flatFragments(chain2).map((f) => f.origin.fs), [
    [{ t: 'rel', d: 5 }],
    [{ t: 'rel', d: 5 }],
    [{ t: 'abs', v: 40 }],
    [{ t: 'rel', d: -5 }],
  ]);

  // coverage: named reset, bare reset and unknown reset name.
  const resets = compile(RESET_ASS, { editableStyles: true });
  check(resets.dialogues[0].slices.map((s) => s.style), ['Default', 'Alt', 'Default', 'Default']);
  check(fsRows(resets), [
    ['D0', 20],
    ['Named', 36],
    ['Bare', 20],
    ['Unknown', 10],
  ]);
  const resetsUpdated = updateStyles(resets, {
    Default: { Fontsize: 40 },
    Alt: { Fontsize: 50 },
  });
  check(fsRows(resetsUpdated), [
    ['D0', 40], // dialogue style Default
    ['Named', 60], // named \rAlt switches the slice base to Alt: 50 * 1.2
    ['Bare', 40], // bare \r returns to the dialogue style
    ['Unknown', 20], // unknown name also returns to Default: 40 * 0.5
  ]);

  // coverage: colour and alpha are tracked independently; \c only clears the
  // RGB override while a previously explicit \1a keeps applying.
  const colours = compile(COLOR_ASS, { editableStyles: true });
  check(projRows(colours), [
    ['Plain', 20, 'FFFFFF', '00'],
    ['SameC', 20, 'FFFFFF', '00'], // explicit white equal to the style white
    ['SameA', 20, 'FFFFFF', '00'], // explicit alpha 00 equal to the style
    ['Both', 20, '0000FF', '80'],
    ['ResetC', 20, 'FFFFFF', '80'], // \c re-deps RGB; explicit alpha 80 persists
  ]);
  const coloursUpdated = updateStyles(colours, {
    Default: { PrimaryColour: '&H4000FF00' },
  });
  check(projRows(coloursUpdated), [
    ['Plain', 20, '00FF00', '40'], // both channels inherit the patched style
    ['SameC', 20, 'FFFFFF', '40'], // explicit equal-old RGB stays explicit; alpha follows
    ['SameA', 20, 'FFFFFF', '00'], // explicit equal-old alpha stays; RGB carried explicit
    ['Both', 20, '0000FF', '80'], // both overrides untouched by the style patch
    ['ResetC', 20, '00FF00', '80'], // \c rejoins the style RGB; \1a 80 remains
  ]);
  check(flatFragments(coloursUpdated)[4].origin.c1, [{ t: 'reset' }]);
  check(flatFragments(coloursUpdated)[3].origin.a1, [{ t: 'abs', v: '80' }]);

  // coverage: explicit margins equal to the style margins are explicit and
  // do not move when the style margins change; raw 0 means inheritance.
  const explicitMargins = compile(MARGIN_EXPLICIT_ASS, { editableStyles: true });
  check(explicitMargins.dialogues[0].margin, { left: 10, right: 10, vertical: 10 });
  check(explicitMargins.dialogues[0].marginOrigin, {
    left: { raw: 10, last: 10 },
    right: { raw: 10, last: 10 },
    vertical: { raw: 10, last: 10 },
  });
  const explicitMarginsUpdated = updateStyles(explicitMargins, {
    Default: { MarginL: 30, MarginR: 30, MarginV: 30 },
  });
  check(explicitMarginsUpdated.dialogues[0].margin, { left: 10, right: 10, vertical: 10 });
  check(eventLine(decompile(explicitMarginsUpdated)).split(',')[5], '10');

  const inheritedMargins = compile(MARGIN_INHERIT_ASS, { editableStyles: true });
  const inheritedMarginsUpdated = updateStyles(inheritedMargins, {
    Default: { MarginL: 30, MarginR: 30, MarginV: 30 },
  });
  check(inheritedMarginsUpdated.dialogues[0].margin, { left: 30, right: 30, vertical: 30 });
  check(eventLine(decompile(inheritedMarginsUpdated)).split(',').slice(5, 8), ['0', '0', '0']);

  // A bare \r clears explicit RGB and alpha overrides: B starts a fresh slice
  // rooted at the dialogue style, so it follows the patched style colour.
  const resetAlpha = compile(RESET_ALPHA_ASS, { editableStyles: true });
  check(projRows(resetAlpha), [
    ['A', 20, '0000FF', '80'],
    ['B', 20, 'FFFFFF', '00'],
  ]);
  const resetAlphaUpdated = updateStyles(resetAlpha, {
    Default: { PrimaryColour: '&H4000FF00' },
  });
  check(projRows(resetAlphaUpdated), [
    ['A', 20, '0000FF', '80'], // explicit overrides survive the style patch
    ['B', 20, '00FF00', '40'], // \r cleared them and B re-inherits the patch
  ]);
  check(eventLine(decompile(resetAlphaUpdated)).includes('{\\r}B'), true);
});

// ---------------------------------------------------------------------------
// Group 3: live-edits — the caller mutates the current document and
// updateStyles reconciles and preserves every structural edit.
// ---------------------------------------------------------------------------

checked('live-edits', async ({ check }) => {
  // coverage: JSON-copy a relative-dependency fragment into another slice
  // position; its source is evaluated against the destination chain/style.
  const doc = compile(FLAGSHIP_ASS, { editableStyles: true });
  const dialogue = doc.dialogues[0];
  const cFragment = dialogue.slices[1].fragments[0]; // C in Alt, rel +2, projected 36
  const cCopy = JSON.parse(JSON.stringify(cFragment));
  dialogue.slices[0].fragments.unshift(cCopy); // [C-copy, A, B] in the Default slice

  const copiedUpdated = updateStyles(doc, {
    Default: { Fontsize: 40 },
    Alt: { Fontsize: 50 },
  });
  const [defaultSlice, altSlice] = copiedUpdated.dialogues[0].slices;
  check(defaultSlice.style, 'Default');
  check(defaultSlice.fragments.map((f) => [f.text, f.tag.fs]), [
    ['C', 48], // copied rel+2 is the first fs op in Default: 40 * 1.2
    ['A', 48], // plain inheritor follows the running relative result
    ['B', 20], // explicit \fs20 cuts back to 20
  ]);
  check(altSlice.fragments.map((f) => [f.text, f.tag.fs]), [
    ['C', 60], // original still evaluated in Alt: 50 * 1.2
  ]);

  // coverage: changing slice.style to another existing style re-roots the
  // saved dependency at the new slice's style; the edit itself is preserved.
  const reRooted = compile(FLAGSHIP_ASS, { editableStyles: true });
  reRooted.dialogues[0].slices[1].style = 'Default';
  const reRootedUpdated = updateStyles(reRooted, {
    Default: { Fontsize: 40 },
    Alt: { Fontsize: 50 },
  });
  check(reRootedUpdated.dialogues[0].slices[1].style, 'Default');
  check(fsRows(reRootedUpdated), [
    ['A', 40],
    ['B', 20],
    ['C', 48], // was Alt-rooted (60); now Default-rooted: 40 * 1.2
  ]);

  // coverage: reordering fragments is kept and the chain rebuilds in the new
  // order. Move the absolute \fs40 fragment R to the front of the chain.
  const reordered = compile(CHAIN_ASS, { editableStyles: true });
  const chainFragments = reordered.dialogues[0].slices[0].fragments;
  const [p, q, r, s] = chainFragments;
  reordered.dialogues[0].slices[0].fragments = [r, p, q, s];
  const reorderedUpdated = updateStyles(reordered, { Default: { Fontsize: 100 } });
  check(fsRows(reorderedUpdated), [
    ['R', 40], // absolute override first
    ['P', 60], // rel +5 on 40 -> 60
    ['Q', 90], // rel +5 on 60 -> 90
    ['S', 45], // rel -5 on the running chain after Q=90: 90*0.5
  ]);

  // coverage: deleting a fragment removes it; survivors keep their saved
  // dependencies and the caller's mutated document is not rewritten.
  const deletedFragmentDoc = compile(FLAGSHIP_ASS, { editableStyles: true });
  deletedFragmentDoc.dialogues[0].slices[0].fragments.splice(1, 1); // remove B (\fs20)
  check(deletedFragmentDoc.dialogues[0].slices[0].fragments.map((f) => f.text), ['A']);
  const deletedFragmentOut = updateStyles(deletedFragmentDoc, {
    Default: { Fontsize: 40 },
    Alt: { Fontsize: 50 },
  });
  check(fsRows(deletedFragmentOut), [
    ['A', 40],
    ['C', 60],
  ]);
  check(deletedFragmentDoc.dialogues[0].slices[0].fragments.map((f) => f.text), ['A']);

  // coverage: a changed tag field becomes a new absolute override.
  const tagChanged = compile(FLAGSHIP_ASS, { editableStyles: true });
  tagChanged.dialogues[0].slices[0].fragments[0].tag.fs = 99; // A: was inherited 20
  const tagChangedUpdated = updateStyles(tagChanged, { Default: { Fontsize: 40 } });
  const changedA = tagChangedUpdated.dialogues[0].slices[0].fragments[0];
  check([changedA.text, changedA.tag.fs, changedA.origin.fs], ['A', 99, [{ t: 'abs', v: 99 }]]);

  // coverage: deleting a tag field cancels the override/relative dependency and
  // the fragment re-inherits from the rebuilt chain (here the Default style).
  const tagDeleted = compile(FLAGSHIP_ASS, { editableStyles: true });
  const bFragment = tagDeleted.dialogues[0].slices[0].fragments[1];
  check(bFragment.text, 'B');
  delete bFragment.tag.fs;
  const tagDeletedUpdated = updateStyles(tagDeleted, { Default: { Fontsize: 40 } });
  const deletedB = tagDeletedUpdated.dialogues[0].slices[0].fragments[1];
  check([deletedB.tag.fs, deletedB.origin.fs], [40, []]);

  // coverage: brand-new fragments without origins use existing tag fields
  // as absolute overrides and missing fields as inheritance through the
  // rebuilt cursor chain.
  const withNew = compile(FLAGSHIP_ASS, { editableStyles: true });
  withNew.dialogues[0].slices[0].fragments.push(
    { tag: { fs: 77 }, text: 'NewAbs', drawing: null },
    { tag: {}, text: 'NewInherit', drawing: null },
    { tag: { c1: '112233' }, text: 'NewColor', drawing: null },
  );
  // A fresh slice with a single tag-less fragment inherits the patched style
  // base directly.
  withNew.dialogues[0].slices.push({
    style: 'Default',
    fragments: [{ tag: {}, text: 'NewStyle', drawing: null }],
  });
  const withNewUpdated = updateStyles(withNew, { Default: { Fontsize: 40 } });
  const newRows = flatFragments(withNewUpdated)
    .filter((f) => ['NewAbs', 'NewInherit', 'NewColor'].includes(f.text))
    .map((f) => [f.text, f.tag.fs, f.tag.c1]);
  check(newRows, [
    ['NewAbs', 77, 'FFFFFF'], // own fs absolute; colour still style-bound
    ['NewInherit', 77, 'FFFFFF'], // no fs tag -> follows the preceding explicit 77
    ['NewColor', 77, '112233'], // no fs tag -> chain 77; own c1 is absolute
  ]);
  check(flatFragments(withNewUpdated).find((f) => f.text === 'NewStyle').tag.fs, 40);
  check(flatFragments(withNewUpdated).find((f) => f.text === 'NewStyle').tag.c1, 'FFFFFF');
  check(flatFragments(withNewUpdated).find((f) => f.text === 'NewAbs').origin.fs, [{ t: 'abs', v: 77 }]);
  check(flatFragments(withNewUpdated).find((f) => f.text === 'NewColor').origin.c1, [{ t: 'abs', v: '112233' }]);

  // Direct margin edits: 0 / deleted side re-inherit; a new non-zero value is
  // explicit and survives the style patch.
  const marginEdit = compile(FLAGSHIP_ASS, { editableStyles: true });
  const dia = marginEdit.dialogues[0];
  dia.margin.left = 0;
  delete dia.margin.right;
  dia.margin.vertical = 55;
  const marginEditUpdated = updateStyles(marginEdit, {
    Default: { MarginL: 99, MarginR: 88, MarginV: 77 },
  });
  check(marginEditUpdated.dialogues[0].margin, { left: 99, right: 88, vertical: 55 });
  check(marginEditUpdated.dialogues[0].marginOrigin, {
    left: { raw: 0, last: 99 },
    right: { raw: 0, last: 88 },
    vertical: { raw: 55, last: 55 },
  });

  // The returned document shares no mutable objects with the input.
  const independent = updateStyles(compile(FLAGSHIP_ASS, { editableStyles: true }), {
    Default: { Fontsize: 40 },
  });
  const source = compile(FLAGSHIP_ASS, { editableStyles: true });
  independent.dialogues[0].slices[0].fragments[0].tag.fs = 1;
  independent.styles.Default.style.Fontsize = 1;
  check(source.dialogues[0].slices[0].fragments[0].tag.fs, 20);
  check(source.styles.Default.style.Fontsize, 20);
  check(independent.dialogues !== source.dialogues, true);

  // Caller edits to dialogue times and fragment text are preserved verbatim.
  const editedContent = compile(FLAGSHIP_ASS, { editableStyles: true });
  editedContent.dialogues[0].start = 12;
  editedContent.dialogues[0].end = 34;
  editedContent.dialogues[0].slices[0].fragments[0].text = 'A-edited';
  const editedContentOut = updateStyles(editedContent, { Default: { Fontsize: 40 } });
  check([editedContentOut.dialogues[0].start, editedContentOut.dialogues[0].end], [12, 34]);
  check(editedContentOut.dialogues[0].slices[0].fragments[0].text, 'A-edited');
  check(editedContentOut.dialogues[0].slices[0].fragments[0].tag.fs, 40);
});

// ---------------------------------------------------------------------------
// Group 4: persistence — decompile to ordinary ASS (dependency syntax
// preserved), save/reload with editableStyles, then keep updating on the
// reloaded branch with hand-computed results identical to the unsaved branch.
// ---------------------------------------------------------------------------

checked('persistence', async ({ check }) => {
  const SAVE_ASS = `[Script Info]
PlayResX: 640
PlayResY: 360
[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, MarginL, MarginR, MarginV
Style: Default,Arial,20,&H00FFFFFF,10,10,10
Style: Alt,Arial,30,&H000000FF,20,20,20
[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:01.00,0:00:03.00,Default,,10,0,0,,A{\\fs20}B{\\rAlt\\fs+2}C{\\1c&H0000FF&\\1a&H80&}D{\\c}E
`;
  const doc0 = compile(SAVE_ASS, { editableStyles: true });
  const patch1 = {
    Default: { Fontsize: 40, PrimaryColour: '&H4000FF00', MarginL: 30 },
    Alt: { Fontsize: 50 },
  };
  const doc1 = updateStyles(doc0, patch1);

  // The saved ASS carries the distinctions in standard syntax, not comments.
  const savedAss = decompile(doc1);
  const savedLine = eventLine(savedAss);
  check(savedLine, 'Dialogue: 0,0:00:01.00,0:00:03.00,Default,,10,0,0,,A{\\fs20}B{\\rAlt\\fs+2}C{\\1c&H0000FF&\\1a&H80&}D{\\c}E');
  check(savedAss.includes('Style: Default,Arial,40,&H4000FF00,'), true);
  check(savedAss.includes('Style: Alt,Arial,50,&H000000FF,'), true);

  // decompile must not mutate the document.
  const doc1Snapshot = JSON.stringify(doc1);
  decompile(doc1);
  check(JSON.stringify(doc1), doc1Snapshot);

  // Actually save to disk and read it back through the public compile entry.
  const file = join(process.env.TMPDIR || tmpdir(), `ass-style-update-${process.pid}-${Date.now()}.ass`);
  try {
    writeFileSync(file, savedAss, 'utf8');
    const reloaded = compile(readFileSync(file, 'utf8'), { editableStyles: true });

    const patch2 = { Alt: { Fontsize: 25, PrimaryColour: '&H00FFFFFF' } };
    const unsavedBranch = updateStyles(doc1, patch2);
    const savedBranch = updateStyles(reloaded, patch2);

    // Hand-computed final projections for both branches:
    //  Default after patch1: fs40, c1=00FF00, a1=40.
    //  Alt after patch2:      fs25, c1=FFFFFF, a1=00.
    //  A inherits Default -> [40,00FF00,40]; B explicit fs20 but inherits
    //  the patched Default colours; C is Alt rel +2 -> 25*1.2=30 with the
    //  patched Alt white; D keeps explicit red RGB + explicit alpha 80 and
    //  inherits C's relative fs 30; E's \c rejoins Alt white RGB while the
    //  explicit alpha 80 from D persists.
    const expected = [
      ['A', 40, '00FF00', '40'],
      ['B', 20, '00FF00', '40'],
      ['C', 30, 'FFFFFF', '00'],
      ['D', 30, '0000FF', '80'],
      ['E', 30, 'FFFFFF', '80'],
    ];
    check(projRows(unsavedBranch), expected);
    check(projRows(savedBranch), expected);
    check(decompile(savedBranch), decompile(unsavedBranch));

    // The reloaded branch can keep updating: one more patch lands on the
    // reloaded dependency graph with hand values.
    const savedBranch3 = updateStyles(savedBranch, { Default: { Fontsize: 80 } });
    check(fsRows(savedBranch3), [
      ['A', 80],
      ['B', 20],
      ['C', 30],
      ['D', 30],
      ['E', 30],
    ]);
  } finally {
    rmSync(file, { force: true });
  }
});

// ---------------------------------------------------------------------------
// Group 5: compatibility — upstream decompiler fixtures, default compile
// output unchanged, \t rejected under the option, other tag families keep
// working and times/order/styles are preserved.
// ---------------------------------------------------------------------------

checked('compatibility', async ({ check }) => {
  // The upstream fixture documents must still decompile exactly as before
  // (they carry no editable sources, so the legacy path is used).
  check(decompile(structuredClone(compiled)), decompiled);
  check(decompile(structuredClone(compiled2)), decompiled2);
  const upstreamCompiled = compile(upstreamText);
  check(upstreamCompiled.dialogues.length, 1);
  check(upstreamCompiled.dialogues[0].slices[0].fragments[0].text, 'text');

  // Default compile/decompile keeps the historical flattened relative output
  // and the baseline hand values.
  const baseline = compile(BASELINE_ASS);
  check(baseline.editableStyles, undefined);
  check(fsRows(baseline), [
    ['A', 24],
    ['B', 20],
  ]);
  const baselineOutput = decompile(baseline);
  check(baselineOutput.includes('{\\fs24}A{\\fs20}B'), true);
  check(baselineOutput.includes('\\fs+2'), false);
  check(typeof updateStyles, 'function');

  // \t animation is explicitly refused when editableStyles is enabled.
  assert.throws(
    () => compile(ANIM_ASS, { editableStyles: true }),
    /editableStyles does not support \\t animation tags/,
  );
  // ...while the same input compiles fine with the option off.
  check(compile(ANIM_ASS).dialogues.length, 4);

  // Position / move / fade / karaoke / drawing keep their compiled values and
  // survive an editable style update and decompile.
  const tagged = compile(TAGS_ASS, { editableStyles: true });
  check(tagged.dialogues.length, 4);
  const [posDia, moveDia, fadeDia, drawDia] = tagged.dialogues;
  check([posDia.start, posDia.end], [1, 3]);
  check(posDia.pos, { x: 100, y: 200 });
  check(moveDia.move, { x1: 0, y1: 0, x2: 50, y2: 60, t1: 0, t2: 0 });
  check(fadeDia.fade, { type: 'fad', t1: 100, t2: 200 });
  check(fadeDia.slices[0].fragments.find((f) => f.text === 'K').tag.kf, 5);
  check(drawDia.slices[0].fragments[0].drawing.instructions.map((i) => i.type), ['M', 'L']);
  check(drawDia.slices[0].fragments[0].text, '');

  const taggedUpdated = updateStyles(tagged, { Default: { Fontsize: 22 } });
  const [posUp, moveUp, fadeUp, drawUp] = taggedUpdated.dialogues;
  check(posUp.pos, { x: 100, y: 200 });
  check(moveUp.move, { x1: 0, y1: 0, x2: 50, y2: 60, t1: 0, t2: 0 });
  check(fadeUp.fade, { type: 'fad', t1: 100, t2: 200 });
  check(fadeUp.slices[0].fragments.find((f) => f.text === 'K').tag.kf, 5);
  check(drawUp.slices[0].fragments[0].drawing.instructions.length, 2);
  check(taggedUpdated.dialogues.map((d) => [d.start, d.end]), [[1, 3], [1, 3], [1, 3], [1, 3]]);
  check(taggedUpdated.dialogues.map((d) => d.slices.map((s) => s.style)), [['Default'], ['Default'], ['Default'], ['Default']]);
  check(tagged.styles.Default.tag.fs, 20); // input not mutated by update
  const taggedOutput = decompile(taggedUpdated);
  check(taggedOutput.includes('\\pos(100,200)}P'), true);
  check(taggedOutput.includes('\\move(0,0,50,60,0,0)}M'), true);
  check(taggedOutput.includes('\\fad(100,200)\\kf5}K'), true);
  check(taggedOutput.includes('m 0 0 l 10 10'), true);

  // Unmodified styles and dialogue order are preserved after a patch.
  const two = compile(FLAGSHIP_ASS, { editableStyles: true });
  const twoUpdated = updateStyles(two, { Default: { Fontsize: 40 } });
  check(Object.keys(twoUpdated.styles), ['Default', 'Alt']);
  check(twoUpdated.styles.Alt.style.Fontsize, 30);
  check(twoUpdated.styles.Alt.tag.c1, '0000FF');
  check(twoUpdated.dialogues.map((d) => [d.start, d.end, d.style]), [[1, 3, 'Default']]);
});
