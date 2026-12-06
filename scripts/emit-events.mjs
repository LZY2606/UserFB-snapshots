#!/usr/bin/env node
// Standalone bundled script: prints a batch of event specs as JSON.
// Usage:
//   node scripts/emit-events.mjs            # all specs, pretty
//   node scripts/emit-events.mjs --late     # mark every spec as late
//   node scripts/emit-events.mjs --at 1700000000000
//   node scripts/emit-events.mjs 3          # only the fourth spec
//
// The server's demo panel can also POST these to /api/ingest. This process
// exists so the events genuinely come from a script bundled with the app,
// not from hand-crafted UI actions alone.

import {makeEvent, EVENT_COUNT} from './event-source.mjs';

const args = process.argv.slice(2);
const atArg = args.find(a => a.startsWith('--at='));
const at = atArg ? Number(atArg.slice('--at='.length)) : undefined;
const late = args.includes('--late');
const only = args.find(a => /^\d+$/.test(a));

const indexes = only === undefined ? [...Array(EVENT_COUNT).keys()] : [Number(only)];
const specs = indexes.map(i => {
  const spec = makeEvent(i, at);
  if (late) spec.late = true;
  return spec;
});

process.stdout.write(JSON.stringify({source: 'scripts/event-source.mjs', late, events: specs}, null, 2) + '\n');
