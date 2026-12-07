// Runnable example for the editable style-update workflow.
// Run directly from source (no npm install):
//   node examples/style-update.mjs
import { writeFileSync, readFileSync, rmSync } from 'node:fs';
import { join } from 'node:path';
import { tmpdir } from 'node:os';
import { compile, updateStyles, decompile } from '../src/index.js';

const text = `[Script Info]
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

const doc = compile(text, { editableStyles: true });
const sizes = (d) => d.dialogues[0].slices.flatMap((s) => s.fragments).map((f) => f.tag.fs);

const next = updateStyles(doc, {
  Default: { Fontsize: 40 },
  Alt: { Fontsize: 50 },
});
console.log('after 20/30 -> 40/50:', sizes(next), '(expected [40, 20, 60])');

const again = updateStyles(next, { Alt: { Fontsize: 25 } });
console.log('after Alt -> 25:    ', sizes(again), '(expected [40, 20, 30])');

// Save the compiled-and-updated document as ordinary ASS, reload it through
// the public compile entry and continue updating.
const file = join(process.env.TMPDIR || tmpdir(), 'ass-style-update-example.ass');
writeFileSync(file, decompile(again), 'utf8');
const saved = compile(readFileSync(file, 'utf8'), { editableStyles: true });
const savedNext = updateStyles(saved, { Default: { PrimaryColour: '&H4000FF00', MarginL: 24 } });
console.log('reloaded + patched:  ', savedNext.dialogues[0].slices
  .flatMap((s) => s.fragments)
  .map((f) => `${f.text}:fs=${f.tag.fs},c1=${f.tag.c1},a1=${f.tag.a1}`));
console.log('saved ASS line:      ', decompile(savedNext).split('\n').find((l) => l.startsWith('Dialogue:')));
rmSync(file, { force: true });
