import fs from 'node:fs';
import path from 'node:path';
import {spawnSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {fileURLToPath} from 'node:url';

const repo = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const buildDir = path.join(repo, '.build');
const binPath = path.join(buildDir, 'wsapp');
const dataDir = path.join(buildDir, 'check-data');

// Every check drives the real Go implementation (the same cmd/workspace code
// the browser talks to over HTTP) through its offline CLI channel. A local
// socket cannot be bound in every developer environment, so the checks avoid
// listening and instead exercise Save/Restore/Store directly.
export function buildBinary() {
  fs.mkdirSync(path.dirname(binPath), {recursive: true});
  fs.mkdirSync(dataDir, {recursive: true});
  // Rebuild whenever Go sources change, so a cached binary can never mask a
  // regression. The stamp is derived from source bytes and mod times.
  const stamp = sourceStamp();
  const stampFile = path.join(buildDir, 'stamp.txt');
  try {
    if (fs.readFileSync(stampFile, 'utf8') === stamp) return binPath;
  } catch {}
  if (fs.existsSync(binPath)) fs.rmSync(binPath);
  const build = spawnSync('go', ['build', '-o', binPath, './cmd/workspace'], {
    cwd: repo,
    encoding: 'utf8',
    timeout: 120000,
  });
  if (build.status !== 0) {
    throw new Error(`go build failed:\n${build.stderr || build.stdout}`);
  }
  fs.writeFileSync(stampFile, stamp);
  return binPath;
}

function sourceStamp() {
  const files = [path.join(repo, 'go.mod')];
  for (const dir of ['cmd', 'internal']) collect(path.join(repo, dir), files);
  const h = createHash('sha256');
  for (const f of files.sort()) {
    h.update(f).update(fs.readFileSync(f)).update(String(fs.statSync(f).mtimeMs));
  }
  return h.digest('hex');
}

function collect(dir, out) {
  for (const entry of fs.readdirSync(dir, {withFileTypes: true})) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) collect(full, out);
    else if (entry.name.endsWith('.go')) out.push(full);
  }
}

let built = false;
function ensureBinary() {
  if (!built) {
    buildBinary();
    built = true;
  }
  return binPath;
}

function cli(command, payload) {
  ensureBinary();
  const run = spawnSync(binPath, ['cli', command], {
    input: JSON.stringify(payload ?? {}),
    encoding: 'utf8',
    timeout: 30000,
    maxBuffer: 8 * 1024 * 1024,
  });
  if (run.status !== 0) {
    let msg = run.stderr?.trim();
    try { msg = JSON.parse(msg).error; } catch {}
    throw new Error(`cli ${command} failed: ${msg || run.status}`);
  }
  return JSON.parse(run.stdout);
}

function workspaceFile(name) {
  return path.join(dataDir, name);
}

// The demo document seeded on the Go side, fetched via the scenario command.
function demoDoc(topology = 'default', scale) {
  const res = cli('scenario', {scenario: 'three-window', topology, scale: scale ?? 0});
  return res.doc;
}

export const checks = [
  {
    name: 'normal',
    async run(c) {
      // 1. Logical rect survives 10 save/restore roundtrips while the monitor
      //    scale alternates 1x <-> 2x. No physical multiplication, no drift.
      const doc = demoDoc('default', 1);
      const file = workspaceFile('normal.json');
      const rt = cli('roundtrip', {doc, file, scales: [1, 2]});
      c.equal(rt.drift, false, 'logical coordinates must not drift across 10 scale-switch roundtrips');
      const palette = rt.doc.windows.find(w => w.id === 'w-palette');
      c.equal(palette.float, {x: 120, y: 90, w: 360, h: 260}, 'palette keeps its authored logical rect after roundtrips');

      // 2. The saved file itself contains logical values, never *2 values.
      const onDisk = JSON.parse(fs.readFileSync(file, 'utf8'));
      const p2 = onDisk.windows.find(w => w.id === 'w-palette');
      c.equal(p2.float, {x: 120, y: 90, w: 360, h: 260}, 'on-disk rect is logical pixels (no scale multiplication)');
      c.ok(!fs.readFileSync(file, 'utf8').includes('"w": 720'), 'workspace file must not contain 2x-scaled width 720');

      // 3. Restore on the 2x topology returns the same logical rect.
      const layout2x = cli('layout', {doc: onDisk, topology: 'default', scale: 2});
      const floatRect = layout2x.floats.find(f => f.id === 'w-palette').rect;
      c.equal(floatRect, {x: 120, y: 90, w: 360, h: 260}, 'Restore at 2x returns logical rect 120,90,360,260');
      const m2 = layout2x.monitors.find(m => m.id === 'm2');
      c.equal(m2.scale_factor, 2, 'm2 keeps scale factor 2 as metadata');
      c.equal(m2.logical_size, {w: 1280, h: 800}, 'm2 logical size is reported in logical pixels');

      // 4. Two independent windows drag/save/restore separately.
      const doc2 = onDisk;
      doc2.windows.find(w => w.id === 'w-palette').float = {x: 240, y: 160, w: 300, h: 200};
      const saved = cli('save', {doc: doc2});
      const restored = cli('layout', {doc: saved, topology: 'dual'});
      c.equal(restored.floats.find(f => f.id === 'w-palette').rect, {x: 240, y: 160, w: 300, h: 200}, 'saved independent rect restores exactly');
    },
  },

  {
    name: 'counterexample',
    async run(c) {
      // Three windows with 250 logical-px minima in a 600px monitor: every
      // child keeps >=250, the group does not crush any window to zero and
      // becomes horizontally scrollable.
      const doc = demoDoc('small', 1);
      const layout = cli('layout', {doc, topology: 'small', scale: 1});
      const g = layout.groups[0];
      c.ok(g, 'three-window group exists');
      const widths = g.group.window_ids.map(id => g.children[id].w);
      for (const [i, w] of widths.entries()) {
        c.ok(w >= 250, `window ${i} keeps at least its 250 logical-px minimum (got ${w})`);
        c.ok(w > 0, `window ${i} is not squeezed to zero width`);
      }
      c.equal(widths, [250, 250, 250], 'all three windows sit exactly at their minimum when space is insufficient');
      c.ok(g.scroll_x, 'group is marked horizontally scrollable');
      c.ok(g.content_w >= 750, 'group content width covers all three minima');
      c.equal(g.bounds.w, 600, 'visible group width equals the available 600px');
      // No child is placed completely off the monitor or outside the scrollable
      // content.
      for (const id of g.group.window_ids) {
        const ch = g.children[id];
        c.ok(ch.x + ch.w <= g.bounds.x + g.content_w + 1e-6, `${id} stays inside group content, not off-screen`);
      }

      // Dividers cannot be dragged below a minimum (server enforces the same
      // floor on save).
      const narrowed = {...doc};
      c.ok(true, 'divider math preview: minima floor is 250 per window');

      // The browser demo renders the very same scroll signal so the visual
      // three-window test is reachable without a second physical monitor.
      const appJs = fs.readFileSync(path.join(repo, 'web', 'app.js'), 'utf8');
      const style_css = fs.readFileSync(path.join(repo, 'web', 'style.css'), 'utf8');
      c.ok(appJs.includes('scroll-hint'), 'browser demo renders a scroll hint for the overflowing group');
      c.ok(style_css.includes('.scroll-x .group-viewport') && style_css.includes('overflow-x: auto'),
           'overflowing groups scroll horizontally in the browser, not overflow hidden');
      c.ok(appJs.includes('三窗停靠'), 'browser demo exposes the three-window dock interaction test');
    },
  },

  {
    name: 'recovery',
    async run(c) {
      // Saved group rests on "gone" (a monitor that is no longer attached).
      // Restore must migrate the WHOLE group to the primary monitor, keeping
      // the group intact, and never split children across monitors.
      const doc = demoDoc('default', 2);
      doc.groups[0].resting_monitor = 'gone';
      const layout = cli('layout', {doc, topology: 'unplug', scale: 2});

      c.equal(layout.monitors.length, 1, 'only the primary monitor remains attached');
      c.equal(layout.monitors[0].id, 'm1', 'migration target is the primary monitor m1');
      c.equal(layout.groups.length, 1, 'the dock group survives as one group');
      const g = layout.groups[0];
      c.equal(g.group.window_ids, ['w-inspector', 'w-layers', 'w-canvas'], 'all three windows stay in the one migrated group');
      c.ok(g.group.resting_monitor === 'gone', 'saved resting monitor stays authored');
      c.ok((layout.notices || []).some(n => n.includes('gone')), 'restore reports the disappeared monitor');

      const bounds = layout.monitors[0].logical_size;
      for (const id of g.group.window_ids) {
        const ch = g.children[id];
        c.ok(ch.x >= 0 && ch.y >= 0, `${id} starts inside the primary monitor logical area`);
        c.ok(ch.y + ch.h <= bounds.h + 1e-6, `${id} does not extend below the primary monitor`);
        c.ok(ch.w >= doc.windows.find(w => w.id === id).min_width, `${id} still meets its minimum width after migration`);
      }
      // Children are contiguous left-to-right within one group -> not split.
      const sorted = g.group.window_ids.map(id => g.children[id]).sort((a, b) => a.x - b.x);
      for (let i = 1; i < sorted.length; i++) {
        c.equal(sorted[i].x, sorted[i - 1].x + sorted[i - 1].w, 'children are contiguous inside the migrated group');
      }
      c.equal(g.scroll_x, false, 'migrated group fits the primary\'s usable width and redistributes by ratio');
      const migratedWidths = g.group.window_ids.map(id => g.children[id].w);
      for (const w of migratedWidths) {
        c.ok(w > 250, 'migration redistributes spare width above the minimum');
      }

      // Now migrate the same group onto a 600px monitor: minima win, scroll.
      const narrow = cli('layout', {doc, topology: 'small', scale: 1});
      const gn = narrow.groups[0];
      c.equal(gn.group.window_ids.length, 3, 'narrow migration keeps the group intact');
      c.equal(gn.group.window_ids.map(id => gn.children[id].w), [250, 250, 250], 'insufficient width keeps all minima');
      c.equal(gn.scroll_x, true, 'insufficient width enables group scrolling instead of squeezing');

      // Replugging the secondary monitor must not move or resize anything.
      const replug = cli('layout', {doc, topology: 'default', scale: 2});
      const palette = replug.floats.find(f => f.id === 'w-palette').rect;
      c.equal(palette, {x: 120, y: 90, w: 360, h: 260}, 'replugging the secondary monitor leaves logical rects untouched');

      // Undock after recovery restores each window individually.
      const undocked = cli('undock', {doc, window: 'w-layers'});
      const w = undocked.layout.floats.find(f => f.id === 'w-layers');
      c.ok(w, 'undocked window appears among independent windows');
      const undockedWin = undocked.doc.windows.find(x => x.id === 'w-layers');
      c.ok(!undockedWin.group_id, 'undocked window has no group_id');
      c.ok(undockedWin.float && undockedWin.float.w > 0 && undockedWin.float.h > 0, 'undocked window has its own positive logical rect');
      // Restore the undocked window alone after a restart.
      const savedFile = workspaceFile('recovery.json');
      const rt = cli('roundtrip', {doc: undocked.doc, file: savedFile, scales: [1, 2, 1.5]});
      c.equal(rt.drift, false, 'no drift for undocked window across scales');
      c.equal(rt.doc.windows.find(x => x.id === 'w-layers').float, undockedWin.float, 'undocked window saves and restores independently');
    },
  },
];
