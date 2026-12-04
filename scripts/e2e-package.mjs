#!/usr/bin/env node
// End-to-end smoke for the REAL installation package via the Go engine's
// stdio protocol (same engine that serves the browser). It:
//   1. builds the wizard binary,
//   2. installs package/ into a fresh $TMPDIR root,
//   3. asserts the journal reaches completed and the rendered config exists,
//   4. executes the installed bin/intranet-desk launcher as a real app artifact.
// Run: node scripts/e2e-package.mjs
import fs from 'node:fs';
import path from 'node:path';
import { spawnSync } from 'node:child_process';
import { buildWizard, EngineClient, tmpRoot, repoRoot } from '../test/lib.mjs';

const root = tmpRoot('wiz-e2e-package');
const pkgDir = path.join(repoRoot, 'package');
const bin = await buildWizard();
const eng = new EngineClient(bin);
await eng.request('hello', {}, 15000);
const init = await eng.request('init', { root, packageDir: pkgDir });
const plan = init.plan;
console.log(`[e2e] root=${root}`);
console.log(`[e2e] package=${plan.package.name}@${plan.package.version} steps=${plan.steps.length}`);
console.log(`[e2e] counts new=${plan.groups.new.length} overwrite=${plan.groups.overwrite.length} config=${plan.groups.config.length} dirs=${plan.groups.dirs.length}`);
console.log(`[e2e] disk peak=${plan.disk.peakBytes} free=${plan.disk.freeBytes} enough=${plan.disk.enough}`);

const finished = eng.waitFor((ev) => ev.type === 'finished', 60000);
await eng.request('start', { delayMs: 0 });
const fin = await finished;
if (fin.status !== 'completed') {
  console.error('[e2e] install did not complete:', fin.status, JSON.stringify(fin.journal?.conflicts || []));
  process.exit(1);
}
const journal = await eng.journal();
console.log(`[e2e] journal status=${journal.status} steps=${journal.steps.length}`);

const cfg = fs.readFileSync(path.join(root, 'conf', 'intranet.conf'), 'utf8');
if (!cfg.includes('SERVER=intranet.example.internal') || cfg.includes('{{')) {
  console.error('[e2e] rendered config wrong:\n' + cfg);
  process.exit(1);
}
const mode = fs.statSync(path.join(root, 'bin', 'intranet-desk')).mode & 0o777;
if (mode !== 0o755) {
  console.error(`[e2e] launcher mode=${mode.toString(8)}, want 755`);
  process.exit(1);
}

// Run the installed application launcher for real.
const run = spawnSync(path.join(root, 'bin', 'intranet-desk'), { encoding: 'utf8' });
if (run.status !== 0 || !run.stdout.includes('内网桌面工作台 1.4.0') || !run.stdout.includes(`APP_HOME=${root}`)) {
  console.error('[e2e] installed launcher failed:', run.status, run.stdout, run.stderr);
  process.exit(1);
}
console.log('[e2e] installed launcher output:');
console.log(run.stdout.split('\n').map((l) => '      ' + l).join('\n'));

const tree = await eng.request('tree');
console.log(`[e2e] tree nodes=${tree.tree.length}`);
await eng.close();
console.log('E2E_PACKAGE_OK');
