const {spawnSync} = require('node:child_process');
const path = require('node:path');
const fs = require('node:fs');
const target = path.join(__dirname, 'contracts.mjs');
if (!fs.existsSync(target)) throw new Error('Missing task_support/contracts.mjs');
const child = spawnSync(process.execPath, [path.join(__dirname, 'target-worker.cjs')], {
  cwd: path.join(__dirname, '..'), encoding: 'utf8', timeout: 60000
});
process.stdout.write(child.stdout || ''); process.stderr.write(child.stderr || '');
const lines = (child.stdout || '').trim().split('\n');
let report; try { report = JSON.parse(lines.at(-1)); } catch (_) {}
if (child.error || child.status !== 0 || !report || report.marker !== 'contracts-completed' ||
    report.groups.join(',') !== ["branch", "draft", "resource", "dismiss", "errors"].join(',') || report.counts.some(n => n < 1)) {
  process.exitCode = 1;
}
