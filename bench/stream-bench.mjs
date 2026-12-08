// Replays a generated WebVTT file through parseByteStream() the way a network
// response would arrive (many small chunks) and through parseText() as one string,
// then compares the cues against parsing the same bytes as a single chunk.
//
//   node --import ./bench/register.mjs bench/stream-bench.mjs [--cues N] [--max-chunk B] [--seed S] [--eol lf|crlf|cr|mixed]
import { parseByteStream, parseText } from 'media-captions';

const args = Object.fromEntries(
  process.argv.slice(2).reduce((acc, a, i, all) => (a.startsWith('--') ? acc.concat([[a.slice(2), all[i + 1]]]) : acc), []),
);
const CUES = Number(args.cues ?? 6000);
const MAX_CHUNK = Number(args['max-chunk'] ?? 512);
const SEED = Number(args.seed ?? 1);
const EOL = args.eol ?? 'crlf';

function rng(s) {
  return () => {
    s = (s + 0x6d2b79f5) | 0;
    let t = Math.imul(s ^ (s >>> 15), 1 | s);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

const pad = (n, w = 2) => String(n).padStart(w, '0');
const stamp = (ms) =>
  `${pad(Math.floor(ms / 3600000))}:${pad(Math.floor(ms / 60000) % 60)}:${pad(Math.floor(ms / 1000) % 60)}.${pad(ms % 1000, 3)}`;

function makeFile(count, rand) {
  const eols = { lf: ['\n'], crlf: ['\r\n'], cr: ['\r'], mixed: ['\n', '\r\n', '\r'] }[EOL];
  let last = '';
  // A bare CR followed by a LF would merge into one CRLF terminator, so keep them apart.
  const nl = () => {
    let eol = eols[Math.floor(rand() * eols.length)];
    if (last === '\r' && eol === '\n') eol = '\r\n';
    return (last = eol);
  };
  let out = 'WEBVTT' + nl() + 'Kind: captions' + nl() + nl();
  let t = 0;
  for (let i = 0; i < count; i++) {
    out += `cue-${i}` + nl();
    out += `${stamp(t)} --> ${stamp(t + 1500)} align:start position:10%` + nl();
    out += `Speaker ${i % 7}: line ${i}` + nl();
    if (i % 3 === 0) out += '<i>second line</i>' + nl();
    out += nl();
    t += 1700;
  }
  return out;
}

function chunked(bytes, rand, maxChunk) {
  const parts = [];
  for (let p = 0; p < bytes.length; ) {
    const n = 1 + Math.floor(rand() * maxChunk);
    parts.push(bytes.slice(p, p + n));
    p += n;
  }
  return parts;
}

const streamOf = (parts) =>
  new ReadableStream({
    pull(controller) {
      if (parts.length) controller.enqueue(parts.shift());
      else controller.close();
    },
  });

const view = (r) => r.cues.map((c) => [c.id, c.startTime, c.endTime, c.text, c.align, c.position]);

const rand = rng(SEED);
const text = makeFile(CUES, rand);
const bytes = new TextEncoder().encode(text);
const mb = bytes.length / 1e6;

const reference = view(await parseByteStream(streamOf([bytes])));

let t0 = performance.now();
const streamed = view(await parseByteStream(streamOf(chunked(bytes, rand, MAX_CHUNK))));
const tStream = performance.now() - t0;

t0 = performance.now();
const whole = view(await parseText(text));
const tText = performance.now() - t0;

const diff = (a, b) => {
  let bad = Math.abs(a.length - b.length);
  for (let i = 0; i < Math.min(a.length, b.length); i++) if (JSON.stringify(a[i]) !== JSON.stringify(b[i])) bad++;
  return bad;
};

console.log(`input: ${CUES} cues, ${mb.toFixed(2)} MB, eol=${EOL}, chunks of 1..${MAX_CHUNK} bytes`);
console.log(`parseByteStream: ${tStream.toFixed(0)} ms (${(mb / (tStream / 1000)).toFixed(2)} MB/s), cues=${streamed.length}, differing from single-chunk=${diff(streamed, reference)}`);
console.log(`parseText:       ${tText.toFixed(0)} ms (${(mb / (tText / 1000)).toFixed(2)} MB/s), cues=${whole.length}, differing from single-chunk=${diff(whole, reference)}`);
