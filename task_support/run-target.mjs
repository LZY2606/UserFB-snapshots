import {spawnSync} from 'node:child_process';
import {statSync} from 'node:fs';
const file = 'test/session.test.mjs';
try {if (!statSync(file).isFile()) throw Error('Missing test module');} catch(e) {console.error(e.message); process.exit(1);}
const result = spawnSync(process.execPath, ['--experimental-vm-modules', '--test', '--test-reporter=tap', file], {encoding:'utf8', timeout:30000});
process.stdout.write(result.stdout || ''); process.stderr.write(result.stderr || '');
const text = result.stdout || '';
const groups = ['ordinary', 'sibling', 'navigation', 'async-result', 'handshake-repeat', 'destroy'];
const ok = groups.every(g => new RegExp('TASK_CASE '+g+' [1-9][0-9]*').test(text));
process.exit(result.status === 0 && ok && !/# (?:SKIP|TODO)/.test(text) ? 0 : 1);
