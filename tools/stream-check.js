#!/usr/bin/env node
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Feeds .ics files to ICAL.StreamParser under different chunkings and compares
// the result with a single write() of the whole file, then streams a large
// generated feed and reports how much live heap the parser holds on to.
//
//   node --expose-gc tools/stream-check.js [--seeds N] [--feed-mb M] [file.ics ...]

import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import ICAL from "../lib/ical/module.js";

const here = path.dirname(fileURLToPath(import.meta.url));

function parseArgs(argv) {
  let opts = { seeds: 40, feedMb: 16, files: [] };
  for (let i = 0; i < argv.length; i++) {
    if (argv[i] === "--seeds") {
      opts.seeds = Number(argv[++i]);
    } else if (argv[i] === "--feed-mb") {
      opts.feedMb = Number(argv[++i]);
    } else {
      opts.files.push(argv[i]);
    }
  }
  if (!opts.files.length) {
    let dir = path.join(here, "..", "samples");
    opts.files = fs.readdirSync(dir).filter(f => f.endsWith(".ics")).sort()
      .map(f => path.join(dir, f));
  }
  return opts;
}

function rng(seed) {
  let s = seed >>> 0 || 1;
  return function() {
    s ^= s << 13; s >>>= 0;
    s ^= s >>> 17;
    s ^= s << 5; s >>>= 0;
    return s / 4294967296;
  };
}

function run(text, sizes) {
  let events = [];
  let parser = new ICAL.StreamParser({
    oncomponent(jcal, line) {
      events.push([line, JSON.stringify(jcal)]);
    }
  });
  try {
    let pos = 0;
    let i = 0;
    while (pos < text.length) {
      let n = sizes(i++);
      parser.write(text.slice(pos, pos + n));
      pos += n;
    }
    parser.end();
  } catch (e) {
    events.push(["error", e.message, e.line]);
  }
  return JSON.stringify(events);
}

function checkFile(file, seeds) {
  let text = fs.readFileSync(file, "utf8");
  let expected = run(text, () => text.length);
  let plans = [["1 char", () => 1]];
  for (let s = 1; s <= seeds; s++) {
    let r = rng(s * 2654435761);
    plans.push(["seed " + s, () => 1 + Math.floor(r() * 24)]);
  }
  let bad = [];
  for (let [name, sizes] of plans) {
    if (run(text, sizes) !== expected) {
      bad.push(name);
    }
  }
  return { plans: plans.length, bad };
}

function* feedLines(targetBytes) {
  let bytes = 0;
  let emit = function*(s) {
    bytes += s.length + 2;
    yield s + "\r\n";
  };
  yield* emit("BEGIN:VCALENDAR");
  yield* emit("VERSION:2.0");
  yield* emit("PRODID:-//stream-check//EN");
  let n = 0;
  while (bytes < targetBytes) {
    n++;
    let day = String(1 + (n % 28)).padStart(2, "0");
    yield* emit("BEGIN:VEVENT");
    yield* emit("UID:feed-" + n + "@example.org");
    yield* emit("DTSTAMP:20240101T000000Z");
    yield* emit("DTSTART;TZID=Europe/Berlin:202402" + day + "T090000");
    yield* emit("DTEND;TZID=Europe/Berlin:202402" + day + "T100000");
    yield* emit("SUMMARY:Planning session " + n);
    let desc = "DESCRIPTION:Agenda item " + n + " - " + "lorem ipsum dolor sit amet ".repeat(6);
    yield* emit(desc.slice(0, 75));
    for (let i = 75; i < desc.length; i += 74) {
      yield* emit(" " + desc.slice(i, i + 74));
    }
    yield* emit("ATTENDEE;CN=\"Room " + (n % 40) + "\";ROLE=REQ-PARTICIPANT:mailto:room" + (n % 40) + "@example.org");
    yield* emit("END:VEVENT");
  }
  yield* emit("END:VCALENDAR");
}

function liveHeap() {
  global.gc();
  return process.memoryUsage().heapUsed;
}

// Roughly 64 KiB pieces, cut in the middle of a line.
function* feedChunks(targetBytes) {
  let pending = "";
  for (let l of feedLines(targetBytes)) {
    pending += l;
    if (pending.length > 65536 + 200) {
      let cut = 65536;
      while (pending[cut - 1] === "\n" || pending[cut] === "\n") {
        cut++;
      }
      yield pending.slice(0, cut);
      pending = pending.slice(cut);
    }
  }
  yield pending;
}

function feedCheck(mb) {
  if (typeof global.gc !== "function") {
    console.log("feed: skipped (run node with --expose-gc)");
    return;
  }
  let warm = new ICAL.StreamParser();
  for (let c of feedChunks(300000)) {
    warm.write(c);
  }
  warm.end();
  warm = null;

  let base = liveHeap();
  let peak = 0;
  let count = 0;
  let total = 0;
  let chunks = 0;
  let parser = new ICAL.StreamParser({ oncomponent() { count++; } });
  let started = process.hrtime.bigint();
  try {
    for (let c of feedChunks(mb * 1024 * 1024)) {
      parser.write(c);
      total += c.length;
      if (++chunks % 16 === 0) {
        peak = Math.max(peak, liveHeap() - base);
      }
    }
    peak = Math.max(peak, liveHeap() - base);
    parser.end();
  } catch (e) {
    console.log("feed: parser threw at line " + e.line + ": " + e.message);
  }
  let ms = Number(process.hrtime.bigint() - started) / 1e6;
  console.log("feed: " + (total / 1048576).toFixed(1) + " MiB, " + count + " components, " +
              "peak live heap +" + (peak / 1048576).toFixed(2) + " MiB, " + ms.toFixed(0) + " ms");
}

let opts = parseArgs(process.argv.slice(2));
let failing = 0;
for (let file of opts.files) {
  let { plans, bad } = checkFile(file, opts.seeds);
  if (bad.length) {
    failing++;
    console.log(path.basename(file) + ": " + bad.length + "/" + plans + " chunkings differ (" +
                bad.slice(0, 4).join(", ") + (bad.length > 4 ? ", ..." : "") + ")");
  }
}
console.log("chunking: " + failing + "/" + opts.files.length + " files differ from a single write()");
feedCheck(opts.feedMb);
