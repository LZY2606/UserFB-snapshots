/*
 * Acceptance verification for the streaming fixes.
 *
 * For every required configuration (HTML, xmlMode, decodeEntities:false)
 * and every fixture, replays the page as one document and through several
 * splitting strategies — including character-by-character and random small
 * chunks with mid-callback pause/backpressure — and compares the coalesced
 * callback sequence against the whole-document run. Also reports the two
 * throughput numbers the task's performance criterion targets.
 *
 *   node scripts/verify.ts                 # 20 random seeds per config/file
 *   node scripts/verify.ts --seeds 60
 */
import { readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";
import { Parser, type ParserOptions } from "../src/Parser.ts";

const args = process.argv.slice(2);
function option(name: string, fallback: number): number {
    const at = args.indexOf(name);
    if (at < 0) return fallback;
    const value = Number(args[at + 1]);
    args.splice(at, 2);
    return value;
}
const seeds = option("--seeds", 20);
const maxChunk = option("--max-chunk", 32);

const files = args.length > 0
    ? args
    : readdirSync("fixtures")
          .filter((name) => name.endsWith(".html"))
          .sort()
          .map((name) => join("fixtures", name));

const CONFIGS: { name: string; options: ParserOptions }[] = [
    { name: "HTML", options: {} },
    { name: "xmlMode", options: { xmlMode: true } },
    { name: "decodeEntities:false", options: { decodeEntities: false } },
    { name: "xmlMode+decodeEntities:false", options: { xmlMode: true, decodeEntities: false } },
];

function random(seed: number): () => number {
    let state = seed >>> 0 || 1;
    return () => {
        state ^= state << 13;
        state ^= state >>> 17;
        state ^= state << 5;
        return (state >>> 0) / 4294967296;
    };
}

/** Coalesced callback sequence, matching scripts/split-replay.ts. */
function record(doc: string, options: ParserOptions, feed: (p: Parser, doc: string) => void): string[] {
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
    const parser = new Parser(
        {
            onopentag: (name, attribs) => push(`open ${name} ${JSON.stringify(attribs)}`),
            onclosetag: (name, implied) => push(`close ${name} ${implied}`),
            ontext: (data) => {
                text += data;
            },
            oncomment: (data) => push(`comment ${JSON.stringify(data)}`),
            oncdatastart: () => push("cdata"),
            oncdataend: () => push("/cdata"),
            onprocessinginstruction: (name, data) =>
                push(`pi ${name} ${JSON.stringify(data)}`),
        },
        options,
    );
    feed(parser, doc);
    flush();
    return out;
}

/**
 * Backpressure feed: pause on every closing tag (re-armed after each
 * resume), write two more chunks while paused, then resume — the same
 * pattern as the socket/downstream scenario. The final drain keeps resuming
 * until no callback requests a pause, so the document is fully consumed.
 */
function pauseFeed(seed: number): (p: Parser, doc: string) => void {
    return (parser, doc) => {
        const next = random(seed);
        let paused = false;
        let held = 0;
        const cbs = (parser as unknown as { cbs: Record<string, unknown> }).cbs;
        const originalOnClose = cbs.onclosetag as
            | ((name: string, implied: boolean) => void)
            | undefined;
        cbs.onclosetag = (name: string, implied: boolean) => {
            originalOnClose?.(name, implied);
            if (!paused) {
                paused = true;
                held = 0;
                parser.pause();
            }
        };
        const resumeDrain = () => {
            for (let guard = 0; guard < 1_000_000 && paused; guard++) {
                paused = false;
                parser.resume();
            }
        };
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
        resumeDrain();
        parser.end();
        resumeDrain();
    };
}

const wholeFeed = (p: Parser, doc: string) => p.end(doc);
const charFeed = (p: Parser, doc: string) => {
    for (let i = 0; i < doc.length; i++) p.write(doc[i]!);
    p.end();
};
const fixedFeed = (size: number) => (p: Parser, doc: string) => {
    for (let i = 0; i < doc.length; i += size) p.write(doc.slice(i, i + size));
    p.end();
};
const randomFeed = (seed: number) => (p: Parser, doc: string) => {
    const next = random(seed);
    for (let i = 0; i < doc.length; ) {
        const size = 1 + Math.floor(next() * maxChunk);
        p.write(doc.slice(i, i + size));
        i += size;
    }
    p.end();
};

function mbPerSecond(doc: string, feed: (p: Parser, d: string) => void): number {
    const times: number[] = [];
    for (let round = 0; round < 3; round++) {
        const parser = new Parser({}, {});
        const start = performance.now();
        feed(parser, doc);
        times.push(performance.now() - start);
    }
    times.sort((a, b) => a - b);
    return doc.length / 1e6 / (times[1]! / 1000);
}

let failures = 0;
let checks = 0;
for (const file of files) {
    const doc = readFileSync(file, "utf8");
    for (const config of CONFIGS) {
        const expected = record(doc, config.options, wholeFeed);
        const cases: [string, (p: Parser, d: string) => void][] = [
            ["char", charFeed],
            ["fixed:1", fixedFeed(1)],
            ["fixed:2", fixedFeed(2)],
            ["fixed:8", fixedFeed(8)],
            ["fixed:32", fixedFeed(32)],
        ];
        for (let seed = 1; seed <= seeds; seed++) {
            cases.push([`random:${seed}`, randomFeed(seed)]);
            cases.push([`pause:${seed}`, pauseFeed(seed)]);
        }
        for (const [label, feed] of cases) {
            checks++;
            const got = record(doc, config.options, feed);
            if (got.join("\n") !== expected.join("\n")) {
                failures++;
                let at = 0;
                while (at < Math.min(expected.length, got.length) && expected[at] === got[at]) at++;
                const clip = (s: string | undefined) =>
                    s === undefined ? "<none>" : s.length > 120 ? `${s.slice(0, 120)}…` : s;
                console.log(
                    `MISMATCH ${file} [${config.name}] ${label} at #${at}\n` +
                        `  whole:   ${clip(expected[at])}\n` +
                        `  replay:  ${clip(got[at])}`,
                );
            }
        }
        console.log(
            `${file} [${config.name}]: ${cases.length} replays match whole (${expected.length} events)`,
        );
    }
    const small = mbPerSecond(doc, randomFeed(1));
    const whole = mbPerSecond(doc, wholeFeed);
    console.log(
        `  throughput ${(doc.length / 1024).toFixed(0)} KiB: ` +
            `1..${maxChunk} B random chunks ${small.toFixed(1)} MB/s | whole ${whole.toFixed(1)} MB/s`,
    );
}
console.log(failures === 0 ? `verify: OK (${checks} replays)` : `verify: ${failures}/${checks} replays mismatched`);
if (failures > 0) process.exitCode = 1;
