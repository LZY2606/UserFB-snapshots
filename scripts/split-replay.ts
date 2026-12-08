/*
 * Replays saved pages through Parser twice: once as a whole document and
 * once cut into random chunks, then compares the callback sequence and
 * reports throughput.
 *
 *   node scripts/split-replay.ts [--seeds 30] [--max-chunk 32] [--pause] [file ...]
 *
 * With --pause the handler pauses the parser on every closing tag, the
 * next two chunks are written while it is paused, then it resumes, the
 * same way our downstream applies backpressure.
 */
import { readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";
import { Parser } from "../src/Parser.ts";

const args = process.argv.slice(2);
function option(name: string, fallback: number): number {
    const at = args.indexOf(name);
    if (at < 0) return fallback;
    const value = Number(args[at + 1]);
    args.splice(at, 2);
    return value;
}
const seeds = option("--seeds", 30);
const maxChunk = option("--max-chunk", 32);
const pauseAt = args.indexOf("--pause");
const withPause = pauseAt >= 0;
if (withPause) args.splice(pauseAt, 1);
const files =
    args.length > 0
        ? args
        : readdirSync("fixtures")
              .filter((name) => name.endsWith(".html"))
              .sort()
              .map((name) => join("fixtures", name));

function random(seed: number): () => number {
    let state = seed >>> 0 || 1;
    return () => {
        state ^= state << 13;
        state ^= state >>> 17;
        state ^= state << 5;
        return (state >>> 0) / 4294967296;
    };
}

type Feed = (parser: Parser, doc: string) => void;

let paused = false;
function resumeAll(parser: Parser) {
    while (paused) {
        paused = false;
        parser.resume();
    }
}

const whole: Feed = (parser, doc) => parser.end(doc);
const randomChunks =
    (seed: number): Feed =>
    (parser, doc) => {
        const next = random(seed);
        let held = 0;
        for (let i = 0; i < doc.length; ) {
            const size = 1 + Math.floor(next() * maxChunk);
            parser.write(doc.slice(i, i + size));
            i += size;
            if (paused && ++held >= 3) {
                held = 0;
                paused = false;
                parser.resume();
            }
        }
        resumeAll(parser);
        parser.end();
        resumeAll(parser);
    };
const fixedChunks =
    (size: number): Feed =>
    (parser, doc) => {
        for (let i = 0; i < doc.length; i += size) {
            parser.write(doc.slice(i, i + size));
        }
        parser.end();
    };

function events(doc: string, feed: Feed): string[] {
    paused = false;
    const out: string[] = [];
    let text = "";
    const flush = () => {
        if (text) out.push(`text ${JSON.stringify(text)}`);
        text = "";
    };
    const push = (line: string) => {
        flush();
        out.push(line);
    };
    const parser = new Parser({
        onopentag: (name, attribs) =>
            push(`open ${name} ${JSON.stringify(attribs)}`),
        onclosetag: (name, implied) => {
            push(`close ${name} ${implied}`);
            if (withPause && feed !== whole && !paused) {
                paused = true;
                parser.pause();
            }
        },
        ontext: (data) => {
            text += data;
        },
        oncomment: (data) => push(`comment ${JSON.stringify(data)}`),
        oncdatastart: () => push("cdata"),
        oncdataend: () => push("/cdata"),
        onprocessinginstruction: (name, data) =>
            push(`pi ${name} ${JSON.stringify(data)}`),
    });
    feed(parser, doc);
    flush();
    return out;
}

function firstDifference(a: string[], b: string[]): number {
    const n = Math.min(a.length, b.length);
    for (let i = 0; i < n; i++) if (a[i] !== b[i]) return i;
    return n;
}

function clip(line: string | undefined): string {
    if (line === undefined) return "<none>";
    return line.length > 100 ? `${line.slice(0, 100)}…` : line;
}

function mbPerSecond(doc: string, feed: Feed): number {
    const times: number[] = [];
    for (let round = 0; round < 3; round++) {
        const parser = new Parser({});
        const start = performance.now();
        feed(parser, doc);
        times.push(performance.now() - start);
    }
    times.sort((a, b) => a - b);
    return doc.length / 1e6 / (times[1] / 1000);
}

let failures = 0;
for (const file of files) {
    const doc = readFileSync(file, "utf8");
    const expected = events(doc, whole);
    let bad = 0;
    let firstSeed = -1;
    let detail = "";
    for (let seed = 1; seed <= seeds; seed++) {
        const got = events(doc, randomChunks(seed));
        if (got.join("\n") === expected.join("\n")) continue;
        bad++;
        if (firstSeed < 0) {
            firstSeed = seed;
            const at = firstDifference(expected, got);
            detail =
                `    event #${at}\n` +
                `      whole:   ${clip(expected[at])}\n` +
                `      chunked: ${clip(got[at])}`;
        }
    }
    failures += bad;
    console.log(
        `${file}: ${(doc.length / 1024).toFixed(0)} KiB, ${expected.length} events, ` +
            `${bad}/${seeds} chunkings differ` +
            (firstSeed > 0 ? ` (first seed ${firstSeed})` : ""),
    );
    if (detail) console.log(detail);
    console.log(
        `  whole ${mbPerSecond(doc, whole).toFixed(1)} MB/s | ` +
            `1..${maxChunk} B chunks ${mbPerSecond(doc, randomChunks(1)).toFixed(1)} MB/s | ` +
            `64 KiB chunks ${mbPerSecond(doc, fixedChunks(65536)).toFixed(1)} MB/s`,
    );
}
console.log(failures === 0 ? "split-replay: OK" : `split-replay: ${failures} mismatching chunkings`);
if (failures > 0) process.exitCode = 1;
