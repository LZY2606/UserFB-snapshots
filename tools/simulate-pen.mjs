#!/usr/bin/env node
// Bundled no-hardware driver. When no pen device is available this script
// stands in for Pointer Events: it drives the SAME pure modules the browser
// uses (stroke lifecycle, contact machine, curve mapping, sample replay) and
// prints one row per sample. No vendor SDK, no smoothing, no image library.
//
// Usage:
//   node tools/simulate-pen.mjs                         # built-in demo profile
//   node tools/simulate-pen.mjs --press 0.2 --release 0.1 \
//        --curve '[[0,0],[0.5,0.2],[1,1]]' --samples '0.21,0.15,0.11,0.09'
//   node tools/simulate-pen.mjs --config config.json    # published snapshot
//
// A config snapshot JSON looks like:
//   {"deviceId":"demo-pen","version":1,
//    "curve":[{"in":0,"out":0},{"in":0.5,"out":0.2},{"in":1,"out":1}],
//    "press":0.2,"release":0.1}

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const webJs = path.join(here, '..', 'cmd', 'penapp', 'web', 'js');
const { validateCurve } = await import(pathToFileURL(path.join(webJs, 'curve.mjs')).href);
const { StrokeManager } = await import(pathToFileURL(path.join(webJs, 'stroke.mjs')).href);
const { replay } = await import(pathToFileURL(path.join(webJs, 'replay.mjs')).href);

function parseArgs(argv) {
  const args = {};
  for (let i = 0; i < argv.length; i += 1) {
    if (argv[i].startsWith('--')) args[argv[i].slice(2)] = argv[++i];
  }
  return args;
}

const args = parseArgs(process.argv.slice(2));

let snapshot;
if (args.config) {
  snapshot = JSON.parse(fs.readFileSync(args.config, 'utf8'));
} else {
  const curve = args.curve
    ? JSON.parse(args.curve).map(([x, y]) => ({ in: x, out: y }))
    : [{ in: 0, out: 0 }, { in: 0.5, out: 0.2 }, { in: 1, out: 1 }];
  snapshot = {
    deviceId: args.device || 'demo-pen',
    version: Number(args.version ?? 1),
    curve,
    press: Number(args.press ?? 0.2),
    release: Number(args.release ?? 0.1),
  };
}

const curveCheck = validateCurve(snapshot.curve);
if (!curveCheck.ok) {
  console.error('非法曲线，拒绝发布/回放：', curveCheck.errors.join('；'));
  process.exit(2);
}
if (!(snapshot.press > snapshot.release)) {
  console.error('非法阈值：press 必须严格大于 release');
  process.exit(2);
}

const samples = args.samples
  ? args.samples.split(',').map((x) => Number(x.trim()))
  : [0, 0.21, 0.35, 0.15, 0.11, 0.09, 0.3, 0.6, 0.05];

console.log(`# device=${snapshot.deviceId} version=${snapshot.version} press=${snapshot.press} release=${snapshot.release}`);
console.log('# 逐样本回放（无滤波）');
console.log('t\traw\tmapped\tcontact\tversion');
for (const row of replay(snapshot, samples)) {
  console.log([row.t, row.raw, row.mapped.toFixed(4), row.contact, row.version].join('\t'));
}

// Also exercise the full stroke lifecycle, including a canceled stroke that
// must not enter the completed-stroke history.
const manager = new StrokeManager();
manager.begin(1, snapshot);
for (const [i, raw] of samples.entries()) manager.sample(1, raw, i);
manager.end(1, 'up');

manager.begin(2, snapshot);
manager.sample(2, 0.5, 0);
manager.end(2, 'cancel'); // pointercancel: excluded from history

console.log(`# completed strokes in history: ${manager.history.length} (canceled stroke excluded)`);
if (manager.history.length !== 1) process.exit(1);
