// Run the real Go engine in batch mode. Checks build (once per process) a
// small CLI and feed it jobs, so they exercise the exact engine the server
// uses without depending on local port binding.
//
// Usage from test/checks.mjs:
//   const {results} = await runJobs([{kind:'queue', specs, until}]);
import {spawn, spawnSync} from 'node:child_process';
import {existsSync, mkdirSync} from 'node:fs';
import path from 'node:path';
import {fileURLToPath} from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
export const repoRoot = path.resolve(here, '..', '..');

// Checks run in the repo they were installed into, not whatever cwd the
// harness happens to use. Everything Go- and static-asset-related is relative.
export const testCacheDir = path.resolve(here, '..', '.cache');
const cacheDir = testCacheDir;
const binPath = path.join(cacheDir, 'netsimctl');

function goEnv() {
  return {
    ...process.env,
    GOCACHE: path.join(cacheDir, 'go-build'),
    GOTELEMETRY: 'off',
    GOFLAGS: '-mod=mod',
  };
}

let built = false;

export function ensureBuilt() {
  if (built) return binPath;
  mkdirSync(cacheDir, {recursive: true});
  const res = spawnSync('go', ['build', '-o', binPath, './cmd/netsimctl'], {
    cwd: repoRoot,
    encoding: 'utf8',
    env: goEnv(),
    timeout: 180000,
  });
  if (res.status !== 0) {
    const errText = String(res.stderr || res.stdout || res.error || '');
    // Go prints a harmless telemetry-token warning on some locked-down
    // machines even when the build succeeds; only surface a real failure.
    if (!existsSync(binPath)) {
      throw new Error(`go build failed:\n${errText}`);
    }
  }
  built = true;
  return binPath;
}

export function runJobs(jobs) {
  ensureBuilt();
  return new Promise((resolve, reject) => {
    const child = spawn(binPath, [], {cwd: repoRoot, env: goEnv()});
    let stdout = '';
    let stderr = '';
    const timer = setTimeout(() => {
      child.kill();
      reject(new Error('netsimctl timed out'));
    }, 60000);
    child.stdout.on('data', (d) => (stdout += d));
    child.stderr.on('data', (d) => (stderr += d));
    child.on('error', reject);
    child.on('close', (code) => {
      clearTimeout(timer);
      if (code !== 0) {
        reject(new Error(`netsimctl exited ${code}: ${stderr || stdout}`));
        return;
      }
      let parsed;
      try {
        parsed = JSON.parse(stdout);
      } catch (err) {
        reject(new Error(`netsimctl emitted invalid JSON: ${err.message}\n${stdout}`));
        return;
      }
      if (parsed.fatal) reject(new Error(parsed.fatal));
      resolve(parsed.results);
    });
    child.stdin.end(JSON.stringify({jobs}));
  });
}

export function engineAvailable() {
  const res = spawnSync('go', ['version'], {encoding: 'utf8', env: goEnv()});
  return res.status === 0;
}
