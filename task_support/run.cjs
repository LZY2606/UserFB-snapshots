'use strict';
const path = require('node:path');
const {spawnSync} = require('node:child_process');
const marker = 'TASK_RESULT=';
if (process.argv[2] === '--child') {
 (async () => {
  let checks = 0;
  const mod = require(path.resolve(__dirname, '../api/tests/layered-navigation.cjs'));
  if (typeof mod.run !== 'function') throw new Error('export async run(check)');
  await mod.run((condition, message) => {
   if (!condition) throw new Error(message || 'assertion failed');
   checks++;
  });
  if (checks < 12) throw new Error('at least 12 executed checks required');
  process.stdout.write(marker + JSON.stringify({completed:true, checks}) + '\n');
 })().catch(e => {console.error(e); process.exitCode = 1});
} else {
 const p = spawnSync(process.execPath, [__filename, '--child'], {encoding:'utf8', timeout:60000});
 process.stdout.write(p.stdout || ''); process.stderr.write(p.stderr || '');
 const lines = (p.stdout || '').split('\n').filter(s => s.startsWith(marker));
 if (p.error || p.status !== 0 || lines.length !== 1) process.exit(1);
 const result = JSON.parse(lines[0].slice(marker.length));
 if (!result.completed || result.checks < 12) process.exit(1);
 console.log('TARGET_OK checks=' + result.checks);
}
