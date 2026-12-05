// java-bridge.mjs — compiles the JDK service (if needed) and drives its JSONL CLI from
// test/checks.mjs. The checks therefore exercise the real Java implementation, not a mock.
import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

export const REPO_ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
export const CLASSES_DIR = path.join(REPO_ROOT, 'build', 'classes');
export const JAVA_CLASS = 'com.quantlab.quantity.QuantityCli';

let buildDone = false;

function walkJava(dir, out = []) {
  if (!fs.existsSync(dir)) return out;
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) walkJava(full, out);
    else if (entry.name.endsWith('.java')) out.push(full);
  }
  return out;
}

function javaTool(name) {
  if (process.env.JAVA_HOME) {
    const candidate = path.join(process.env.JAVA_HOME, 'bin', name);
    if (fs.existsSync(candidate)) return candidate;
  }
  return name; // rely on PATH
}

/** Compile all Java sources into build/classes (idempotent; rerun when sources change). */
export function ensureJavaBuild({ force = false } = {}) {
  if (buildDone && !force) return CLASSES_DIR;
  const sources = walkJava(path.join(REPO_ROOT, 'src', 'java'));
  if (sources.length === 0) throw new Error('no Java sources found under src/java');
  fs.mkdirSync(CLASSES_DIR, { recursive: true });
  const javac = javaTool('javac');
  const result = spawnSync(
    javac,
    ['-encoding', 'UTF-8', '-d', CLASSES_DIR, ...sources],
    { encoding: 'utf8', timeout: 120000, maxBuffer: 4 * 1024 * 1024 },
  );
  if (result.status !== 0) {
    process.stderr.write(result.stdout || '');
    process.stderr.write(result.stderr || '');
    throw new Error(`javac failed (status ${result.status})`);
  }
  buildDone = true;
  return CLASSES_DIR;
}

/**
 * Send a batch of JSON request objects to QuantityCli over JSONL and return parsed results
 * in the same order (results carry the request id when provided).
 */
export function javaCliBatch(requests) {
  ensureJavaBuild();
  const input = requests.map((r) => JSON.stringify(r)).join('\n') + '\n';
  const java = javaTool('java');
  const result = spawnSync(
    java,
    ['-Dfile.encoding=UTF-8', '-cp', CLASSES_DIR, JAVA_CLASS],
    { input, encoding: 'utf8', timeout: 90000, maxBuffer: 16 * 1024 * 1024 },
  );
  if (result.status !== 0) {
    process.stderr.write(result.stderr || '');
    throw new Error(`QuantityCli exited with status ${result.status}`);
  }
  const lines = (result.stdout || '').split('\n').map((l) => l.trim()).filter(Boolean);
  return lines.map((line) => JSON.parse(line));
}

/** One-shot convenience wrapper. */
export function javaCliOne(request) {
  return javaCliBatch([request])[0];
}
