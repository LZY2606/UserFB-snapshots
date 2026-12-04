// End-to-end checks against the REAL Go implementation.
//
// The grading harness (task_support/run-checks.mjs) runs this file with Node.
// The sandbox used while authoring forbids listening on TCP ports, so instead
// of driving the HTTP server these checks build the actual application binary
// and drive its JSON CLI mode (`boolmod cli`). The CLI and the HTTP handlers
// call the same server.Dispatch -> core.* functions: there is no second,
// test-only implementation. One CLI process keeps one in-memory library, so
// requests that depend on each other are batched into a single invocation.
// Browser-only interaction is documented in docs/browser-demo.md.
import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

const repoRoot = join(dirname(fileURLToPath(import.meta.url)), '..');
const binDir = join(process.env.TMPDIR || tmpdir(), 'boolmod-checks');
mkdirSync(binDir, { recursive: true });
const bin = join(binDir, process.platform === 'win32' ? 'boolmod.exe' : 'boolmod');

function runGo(args) {
  const r = spawnSync(process.platform === 'win32' ? 'go.exe' : 'go', args, {
    cwd: repoRoot, encoding: 'utf8', timeout: 120000,
  });
  if (r.status !== 0) throw new Error((r.stderr || r.stdout || 'go command failed'));
  return r.stdout;
}

// Build once, then every check talks to the real binary.
if (!existsSync(bin) || process.env.BOOLMOD_REBUILD === '1') {
  runGo(['build', '-o', bin, './cmd/boolmod']);
}

let seq = 0;
const nextId = () => 'r' + ++seq;

// One CLI process = one fresh seeded in-memory library.
function cli(requests) {
  const r = spawnSync(bin, ['cli'], {
    cwd: repoRoot, input: JSON.stringify(requests), encoding: 'utf8', timeout: 60000,
  });
  if (r.status !== 0) throw new Error('boolmod cli failed: ' + r.stderr);
  const responses = JSON.parse(r.stdout);
  return new Map(responses.map((x) => [x.id, x]));
}

// A minimal valid one-gate module draft used to build fresh fixtures.
function gateDraft(moduleId, gate, pos = { x: 220, y: 140 }) {
  return {
    moduleId,
    ports: [
      { id: 'a', name: 'a', dir: 'in' },
      { id: 'b', name: 'b', dir: 'in' },
      { id: 'y', name: 'y', dir: 'out' },
    ],
    nodes: [{ id: 'g', kind: 'gate', gate, pos }],
    wires: [
      { srcNode: '', srcPort: 'a', dstNode: 'g', dstPort: 'in1' },
      { srcNode: '', srcPort: 'b', dstNode: 'g', dstPort: 'in2' },
      { srcNode: 'g', srcPort: 'out', dstNode: '', dstPort: 'y' },
    ],
  };
}

export const checks = [
  // ---------------- normal: equivalence + exhaustive enumeration ----------------
  {
    name: 'normal',
    async run(c) {
      // The materials/cases.json normal case: a AND b vs a OR b, plus a
      // renamed/repositioned equivalent draft committed in the same process.
      const ids = { cmp: nextId(), commit: nextId(), eq: nextId() };
      const renamed = gateDraft('eqmod', 'AND', { x: 700, y: 500 });
      renamed.ports[0].name = '第一个';
      const byId = cli([
        { id: ids.cmp, op: 'compare', old: 'm@1', new: 'm@2' },
        { id: ids.commit, op: 'commit', version: renamed },
        { id: ids.eq, op: 'compare', old: 'm@1', new: 'eqmod@1' },
      ]);

      const r = byId.get(ids.cmp);
      c.equal(r.ok, true, 'compare must succeed');
      const d = r.data;
      c.equal(d.compatible, true, 'same port IDs => compatible');
      c.equal(d.equivalent, false, 'AND vs OR are not equivalent');
      c.equal(d.checked, 2, 'the first mismatch is reached on the 2nd vector');
      c.equal(d.counterexample.map((b) => b.bit).join(''), '01',
        'counterexample must be the lexicographically smallest vector 01');
      c.equal(d.counterexample.map((b) => b.portId), ['a', 'b'],
        'vector bits are ordered by stable input port ID');
      c.equal(d.firstDiffOutput, 'y', 'only output y, ordered by ID');
      c.equal(d.oldOutputs.y, false, 'AND(0,1) = 0');
      c.equal(d.newOutputs.y, true, 'OR(0,1) = 1');
      c.ok(d.oldTrace && d.newTrace, 'both sides must carry a divergence trace');
      const gateNode = d.oldTrace.children.find((n) => n.kind === 'gate');
      c.equal(gateNode.gate, 'AND', 'trace expands the output to its driving gate');
      c.equal(gateNode.children.map((n) => n.pin).sort(), ['a', 'b'],
        'trace leaves name the actual input port IDs');

      // Same stable IDs/wires, only display names and node positions changed.
      c.equal(byId.get(ids.commit).ok, true, 'renamed draft must commit');
      const eq = byId.get(ids.eq).data;
      c.equal(eq.equivalent, true, 'renamed display labels must not break ID-based equivalence');
      c.equal(eq.checked, 4, 'equivalent circuits require checking every 2^2 vector');
    },
  },

  // ---------------- counterexample: shared submodule, mixed versions ----------------
  {
    name: 'counterexample',
    async run(c) {
      const ids = { rb: nextId(), lib: nextId(), cmp: nextId(), c1: nextId(), c2: nextId(), lc: nextId() };
      const tag = Date.now().toString(36);
      const v1 = gateDraft('lay' + tag, 'XOR', { x: 10, y: 10 });
      const v2 = gateDraft('lay' + tag, 'XOR', { x: 999, y: 777 });
      const byId = cli([
        { id: ids.rb, op: 'rebind', moduleId: 'top', version: 1, changes: [{ nodeId: 'x', fullId: 'm@2' }] },
        { id: ids.lib, op: 'library' },
        { id: ids.cmp, op: 'compare', old: 'top@1', new: 'top@2' },
        { id: ids.c1, op: 'commit', version: v1 },
        { id: ids.c2, op: 'commit', version: v2 },
        { id: ids.lc, op: 'compare', old: 'lay' + tag + '@1', new: 'lay' + tag + '@2' },
      ]);

      // Atomic rebind: x moves m@1 -> m@2, sibling y stays on m@1.
      c.equal(byId.get(ids.rb).ok, true, 'the single-instance upgrade must commit');
      const top2 = byId.get(ids.rb).data;
      const binding = Object.fromEntries(top2.nodes.map((n) => [n.id, n.moduleId]));
      c.equal(binding.x, 'm@2', 'x is upgraded');
      c.equal(binding.y, 'm@1', 'y keeps the old version, shared-module edits do not leak');
      c.equal(top2.version, 2, 'rebind creates a new immutable host version');

      // The previous revision is intact and still binds both instances to m@1.
      const top1 = byId.get(ids.lib).data.versions['top@1'];
      c.ok(top1, 'top@1 must still exist after the upgrade');
      c.equal(top1.nodes.every((n) => n.moduleId === 'm@1'), true,
        'the old revision is never rewritten');

      // Hierarchical root comparison: 01, first divergence on ox, trace via x.
      const d = byId.get(ids.cmp).data;
      c.equal(d.equivalent, false, 'upgrading one of two instances changes behavior');
      c.equal(d.counterexample.map((b) => b.bit).join(''), '01', 'smallest root vector is 01');
      c.equal(d.firstDiffOutput, 'ox', 'outputs are visited by ID: ox before oy');
      c.equal(d.oldOutputs.ox, false, 'old x = AND(0,1) = 0');
      c.equal(d.newOutputs.ox, true, 'new x = OR(0,1) = 1');
      c.equal(d.newOutputs.oy, false, 'y is still AND(0,1) = 0');
      const inst = d.newTrace.children.find((n) => n.kind === 'instance');
      c.equal(inst.label.includes('m@2'), true, 'trace names the upgraded bound version');
      c.equal(inst.path, ['x'], 'trace carries the hierarchical instance path');

      // Layout invariance: identical topology at wildly different coordinates.
      c.equal(byId.get(ids.c1).ok && byId.get(ids.c2).ok, true, 'both layout variants commit');
      const lay = byId.get(ids.lc).data;
      c.equal(lay.equivalent, true, 'node arrangement must not change semantics');
      c.equal(lay.checked, 4, 'all vectors checked regardless of layout');
    },
  },

  // ---------------- recovery: whole-submission rejection, nothing half-applied ----------------
  {
    name: 'recovery',
    async run(c) {
      const ids = { bad: nextId(), lib: nextId(), ev: nextId(), dang: nextId(), cyc: nextId() };
      const dangling = gateDraft('dangmod', 'AND');
      dangling.wires = dangling.wires.filter((w) => w.dstPort !== 'in2'); // in2 floats
      const cyclic = {
        moduleId: 'cycmod',
        ports: [
          { id: 'a', name: 'a', dir: 'in' },
          { id: 'y', name: 'y', dir: 'out' },
        ],
        nodes: [
          { id: 'g1', kind: 'gate', gate: 'AND', pos: { x: 100, y: 100 } },
          { id: 'g2', kind: 'gate', gate: 'OR', pos: { x: 300, y: 100 } },
        ],
        wires: [
          { srcNode: '', srcPort: 'a', dstNode: 'g1', dstPort: 'in1' },
          { srcNode: 'g2', srcPort: 'out', dstNode: 'g1', dstPort: 'in2' },
          { srcNode: 'g1', srcPort: 'out', dstNode: 'g2', dstPort: 'in1' },
          { srcNode: '', srcPort: 'a', dstNode: 'g2', dstPort: 'in2' },
          { srcNode: 'g1', srcPort: 'out', dstNode: '', dstPort: 'y' },
        ],
      };
      const byId = cli([
        { id: ids.bad, op: 'rebind', moduleId: 'host', version: 1, changes: [{ nodeId: 'z', fullId: 'q@2' }] },
        { id: ids.lib, op: 'library' },
        { id: ids.ev, op: 'eval', full: 'host@1', input: { a: true, b: false } },
        { id: ids.dang, op: 'commit', version: dangling },
        { id: ids.cyc, op: 'commit', version: cyclic },
      ]);

      // 1) Removed port blocks the whole rebind submission.
      c.equal(byId.get(ids.bad).ok, false, 'the rebind submission must be rejected');
      const codes = byId.get(ids.bad).error.problems.map((p) => p.code);
      c.ok(codes.includes('rebind.port.removed'), 'removed port is reported: ' + codes.join(','));

      // Atomicity: no host@2, host@1 keeps its binding and all three wires.
      c.equal(!!byId.get(ids.lib).data.versions['host@2'], false,
        'a rejected submission must not leave a half-updated version');
      const host1 = byId.get(ids.lib).data.versions['host@1'];
      c.equal(host1.nodes[0].moduleId, 'q@1', 'the original binding is preserved');
      c.equal(host1.wires.length, 3, 'the original wires (including the one into p) are preserved');
      c.equal(byId.get(ids.ev).data.outputs.oy, false, 'the preserved circuit still evaluates');

      // 2) Dangling input is blocked by the same validation layer.
      c.equal(byId.get(ids.dang).ok, false, 'a dangling input cannot be committed');
      c.ok(byId.get(ids.dang).error.problems.some((p) => p.code === 'wire.input.dangling'),
        'dangling input is the reported reason');

      // 3) Combinational loop is blocked before any recursive expansion.
      c.equal(byId.get(ids.cyc).ok, false, 'a cyclic circuit cannot be committed');
      c.ok(byId.get(ids.cyc).error.problems.some((p) => p.code === 'circuit.cycle'),
        'the combinational cycle is reported');

      // 4) Port direction mismatch blocks a multi-step fixture + rebind, all in
      //    one process: base@1 (p is an input), base@2 (p flipped to output),
      //    a host bound to @1, then the attempted upgrade.
      const tag = Date.now().toString(36);
      const base = {
        moduleId: 'dir' + tag,
        ports: [
          { id: 'a', name: 'a', dir: 'in' },
          { id: 'p', name: 'p', dir: 'in' },
          { id: 'y', name: 'y', dir: 'out' },
        ],
        nodes: [{ id: 'g', kind: 'gate', gate: 'AND', pos: { x: 1, y: 1 } }],
        wires: [
          { srcNode: '', srcPort: 'a', dstNode: 'g', dstPort: 'in1' },
          { srcNode: '', srcPort: 'p', dstNode: 'g', dstPort: 'in2' },
          { srcNode: 'g', srcPort: 'out', dstNode: '', dstPort: 'y' },
        ],
      };
      const flipped = JSON.parse(JSON.stringify(base));
      flipped.ports[1].dir = 'out';
      flipped.nodes = [{ id: 'g', kind: 'gate', gate: 'NOT', pos: { x: 1, y: 1 } }];
      flipped.wires = [
        { srcNode: '', srcPort: 'a', dstNode: 'g', dstPort: 'in1' },
        { srcNode: 'g', srcPort: 'out', dstNode: '', dstPort: 'y' },
        { srcNode: 'g', srcPort: 'out', dstNode: '', dstPort: 'p' },
      ];
      const host = {
        moduleId: 'dirh' + tag,
        ports: [
          { id: 'a', name: 'a', dir: 'in' },
          { id: 'b', name: 'b', dir: 'in' },
          { id: 'oy', name: 'oy', dir: 'out' },
        ],
        nodes: [{ id: 'z', kind: 'instance', moduleId: base.moduleId + '@1', pos: { x: 1, y: 1 } }],
        wires: [
          { srcNode: '', srcPort: 'a', dstNode: 'z', dstPort: 'a' },
          { srcNode: '', srcPort: 'b', dstNode: 'z', dstPort: 'p' },
          { srcNode: 'z', srcPort: 'y', dstNode: '', dstPort: 'oy' },
        ],
      };
      const fids = { b: nextId(), f: nextId(), h: nextId(), rb: nextId() };
      const r2 = cli([
        { id: fids.b, op: 'commit', version: base },
        { id: fids.f, op: 'commit', version: flipped },
        { id: fids.h, op: 'commit', version: host },
        { id: fids.rb, op: 'rebind', moduleId: host.moduleId, version: 1,
          changes: [{ nodeId: 'z', fullId: base.moduleId + '@2' }] },
      ]);
      c.equal(r2.get(fids.b).ok && r2.get(fids.f).ok && r2.get(fids.h).ok, true,
        'direction-fixture modules must commit');
      c.equal(r2.get(fids.rb).ok, false, 'direction mismatch must block the whole rebind');
      c.ok(r2.get(fids.rb).error.problems.some((p) => p.code === 'rebind.port.direction'),
        'direction mismatch is reported');

      if (process.env.BOOLMOD_CLEAN_BIN === '1') rmSync(binDir, { recursive: true, force: true });
    },
  },
];
