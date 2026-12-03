// test/checks.mjs
//
// End-to-end checks for the SecBox training application.
//
// The real application implementation is exercised through the Go CLI built
// from this repository (the same internal/container + internal/spool code
// the web server uses). Node only performs byte-level framing and tampering,
// reusing the exact module the browser loads (web/secbox-format.js); it does
// not implement any cryptography.
//
// Groups (names required by task_support/run-checks.mjs):
//   normal         - legitimate round trip + valid chunks with a removed
//                    manifest are rejected and publish no plaintext
//   counterexample - truncation, reorder, duplication, cross-container
//                    splice, byte tamper are all rejected wholesale
//   recovery       - empty file with an authenticated manifest is accepted,
//                    and a legitimate import after failures is not polluted

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {fileURLToPath} from 'node:url';
import {spawnSync} from 'node:child_process';
import {
	parseContainer,
	truncateTail,
	reorderChunks,
	duplicateChunk,
	spliceCrossContainers,
	tamperByte,
	assertUniqueNonces,
	KIND_DATA,
	KIND_MANIFEST,
} from '../web/secbox-format.js';

const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const workDir = fs.mkdtempSync(path.join(os.tmpdir(), 'secbox-checks-'));
const binPath = path.join(workDir, 'secbox');
const CHUNK = 64 * 1024;
const AUTH_EXIT = 3; // CLI contract: authentication/structure failure

function run(args, opts = {}) {
	const res = spawnSync(binPath, args, {
		cwd: repoRoot,
		encoding: 'utf8',
		env: {...process.env, GOTELEMETRY: 'off'},
		...opts,
	});
	return res;
}

function goBuild() {
	const res = spawnSync(
		process.env.GO || 'go',
		['build', '-o', binPath, './cmd/secbox'],
		{cwd: repoRoot, encoding: 'utf8', env: {...process.env, GOTELEMETRY: 'off'}},
	);
	if (res.status !== 0) {
		throw new Error('failed to build secbox CLI: ' + (res.stderr || res.stdout));
	}
}

function keygen() {
	const res = run(['keygen']);
	if (res.status !== 0) throw new Error('keygen failed: ' + res.stderr);
	const key = res.stdout.trim();
	if (!/^[0-9a-f]{64}$/.test(key)) throw new Error('keygen produced malformed key');
	return key;
}

function p(...parts) {
	return path.join(workDir, ...parts);
}

function writePlaintext(name, size, fillByte) {
	const buf = Buffer.alloc(size, fillByte ?? 0x41);
	const file = p(name);
	fs.writeFileSync(file, buf);
	return {file, buf};
}

function encrypt(key, inFile, outName) {
	const out = p(outName);
	const res = run(['encrypt', '-key', key, '-in', inFile, '-out', out]);
	if (res.status !== 0) throw new Error('encrypt failed: ' + res.stderr);
	return out;
}

// Decrypt into a fresh spool directory so the checks can prove that no
// spooled ciphertext survives any run.
function decryptAttempt(key, containerFile, outName) {
	const spoolDir = fs.mkdtempSync(path.join(workDir, 'spool-'));
	const out = p(outName);
	fs.rmSync(out, {force: true});
	const res = run(['decrypt', '-key', key, '-in', containerFile, '-out', out, '-spool-dir', spoolDir]);
	const spoolLeft = fs.readdirSync(spoolDir).filter(f => f.startsWith('secbox-spool-'));
	fs.rmSync(spoolDir, {recursive: true, force: true});
	return {
		status: res.status,
		stderr: res.stderr,
		outExists: fs.existsSync(out),
		outBytes: fs.existsSync(out) ? fs.readFileSync(out) : null,
		spoolLeft,
	};
}

function writeVariant(name, bytes) {
	const file = p(name);
	fs.writeFileSync(file, bytes);
	return file;
}

goBuild();

export const checks = [
	{
		name: 'normal',
		async run(c) {
			const key = keygen();

			// A second independently generated key must be different: every
			// container gets its own random 32-byte key.
			c.ok(key !== keygen(), 'each keygen returns an independent random key');
			c.equal(Buffer.from(key, 'hex').length, 32, 'key is exactly 32 bytes');

			// Two data chunks (64 KiB + 100 bytes) plus a closing manifest.
			const {file: plainFile, buf: plain} = writePlaintext('normal.bin', CHUNK + 100, 0x42);
			const box = encrypt(key, plainFile, 'normal.secbox');
			const boxBytes = fs.readFileSync(box);
			const {records} = parseContainer(boxBytes);
			c.equal(records.length, 3, 'container has two data records and one manifest');
			c.equal(records.at(-1).kind, KIND_MANIFEST, 'last record is the manifest');
			c.equal(assertUniqueNonces(boxBytes), records.length, 'all nonces are unique, manifest nonce included');

			// Legitimate import: full two-pass verification then plaintext.
			const good = decryptAttempt(key, box, 'normal.out');
			c.equal(good.status, 0, 'legitimate container decrypts successfully');
			c.ok(good.outExists, 'plaintext output is published after full verification');
			c.equal(good.outBytes.equals(plain), true, 'round-tripped plaintext matches the original bytes');
			c.equal(good.spoolLeft.length, 0, 'spooled ciphertext is removed after success');

			// cases.json normal case: valid chunks but manifest removed.
			const truncated = writeVariant('normal-no-manifest.secbox', truncateTail(boxBytes));
			const bad = decryptAttempt(key, truncated, 'normal-no-manifest.out');
			c.equal(bad.status, AUTH_EXIT, 'missing manifest is rejected with the auth exit code');
			c.equal(bad.outExists, false, 'no plaintext file is created when the manifest is missing');
			c.equal(bad.outBytes, null, 'preview/download equivalent stays empty despite valid prefix chunks');
			c.equal(bad.spoolLeft.length, 0, 'spooled ciphertext is cleaned up after the failure');
		},
	},

	{
		name: 'counterexample',
		async run(c) {
			const key = keygen();
			// Three data chunks so chunk indices 0,1,2 can be reordered.
			const {file: plainFile} = writePlaintext('ce.bin', 2 * CHUNK + 5, 0x43);
			const box = encrypt(key, plainFile, 'ce.secbox');
			const boxBytes = fs.readFileSync(box);
			const parsed = parseContainer(boxBytes);
			c.equal(parsed.records.filter(r => r.kind === KIND_DATA).length, 3, 'fixture has three data chunks');

			// Reorder [0,2,1]: the prefix record still authenticates on its
			// own, yet the whole container must be rejected, with no prefix
			// plaintext ever published.
			const reordered = writeVariant('ce-reorder.secbox', reorderChunks(boxBytes));
			const r1 = decryptAttempt(key, reordered, 'ce-reorder.out');
			c.equal(r1.status, AUTH_EXIT, 'swapped chunks are rejected');
			c.equal(r1.outExists, false, 'no authenticated prefix is published after reorder');
			c.equal(r1.spoolLeft.length, 0, 'spool is removed after reorder failure');

			// Duplicate chunk.
			const dup = writeVariant('ce-dup.secbox', duplicateChunk(boxBytes));
			const r2 = decryptAttempt(key, dup, 'ce-dup.out');
			c.equal(r2.status, AUTH_EXIT, 'duplicated chunk is rejected');
			c.equal(r2.outExists, false, 'no plaintext is published for a duplicated chunk');

			// Single ciphertext byte flip.
			const flipped = writeVariant('ce-flip.secbox', tamperByte(boxBytes));
			const r3 = decryptAttempt(key, flipped, 'ce-flip.out');
			c.equal(r3.status, AUTH_EXIT, 'tampered ciphertext fails GCM authentication');
			c.equal(r3.outExists, false, 'no plaintext is published for tampered ciphertext');

			// Cross-container splice: a record encrypted under another key.
			const keyB = keygen();
			const {file: plainFileB} = writePlaintext('ce-b.bin', CHUNK + 7, 0x44);
			const boxB = encrypt(keyB, plainFileB, 'ce-b.secbox');
			const spliced = writeVariant('ce-splice.secbox',
				spliceCrossContainers(boxBytes, fs.readFileSync(boxB)));
			const r4 = decryptAttempt(key, spliced, 'ce-splice.out');
			c.equal(r4.status, AUTH_EXIT, 'cross-container splice is rejected under container A key');
			c.equal(r4.outExists, false, 'no plaintext is published for a spliced container');
			c.equal(r4.spoolLeft.length, 0, 'spool is removed after splice failure');

			// Truncation inside a record body.
			const cut = writeVariant('ce-cut.secbox', boxBytes.subarray(0, boxBytes.length - 3));
			const r5 = decryptAttempt(key, cut, 'ce-cut.out');
			c.equal(r5.status, AUTH_EXIT, 'truncated record body is rejected');
			c.equal(r5.outExists, false, 'no plaintext is published for a truncated container');

			// Wrong key behaves like an authentication failure, never a crash.
			const r6 = decryptAttempt(keyB, box, 'ce-wrongkey.out');
			c.equal(r6.status, AUTH_EXIT, 'decryption with a foreign key is rejected');
			c.equal(r6.outExists, false, 'no plaintext is published under a wrong key');
		},
	},

	{
		name: 'recovery',
		async run(c) {
			const key = keygen();

			// Legal empty file: zero data chunks, but an authenticated
			// closing manifest must still be present.
			const emptyFile = p('empty.bin');
			fs.writeFileSync(emptyFile, Buffer.alloc(0));
			const emptyBox = encrypt(key, emptyFile, 'empty.secbox');
			const emptyBytes = fs.readFileSync(emptyBox);
			const {records} = parseContainer(emptyBytes);
			c.equal(records.length, 1, 'empty container holds exactly one record');
			c.equal(records[0].kind, KIND_MANIFEST, 'the sole record is the authenticated manifest');
			c.equal(assertUniqueNonces(emptyBytes), 1, 'manifest nonce is present and unique');

			const r1 = decryptAttempt(key, emptyBox, 'empty.out');
			c.equal(r1.status, 0, 'legal empty file decrypts successfully');
			c.ok(r1.outExists, 'empty plaintext still materialises as a file');
			c.equal(r1.outBytes.length, 0, 'recovered plaintext is zero bytes');
			c.equal(r1.spoolLeft.length, 0, 'spool is removed after empty-file success');

			// Pollution check: a failed attack must not affect a subsequent
			// legitimate import with the same key and working directory.
			const bad = writeVariant('empty-tail-cut.secbox', truncateTail(emptyBytes));
			const fail = decryptAttempt(key, bad, 'empty-tail-cut.out');
			c.equal(fail.status, AUTH_EXIT, 'empty input without manifest is rejected');
			c.equal(fail.outExists, false, 'failure creates no plaintext file');

			const {file: plainFile, buf: plain} = writePlaintext('recover.bin', 3 * CHUNK + 11, 0x45);
			const box = encrypt(key, plainFile, 'recover.secbox');
			const retry = decryptAttempt(key, box, 'recover.out');
			c.equal(retry.status, 0, 'legitimate import after failures is accepted');
			c.equal(retry.outBytes.equals(plain), true, 'post-failure plaintext is byte-for-byte correct');
			c.equal(retry.spoolLeft.length, 0, 'no spool residue leaks between attempts');

			// A second consecutive failure followed by another success keeps
			// the state clean as well.
			const flipped = writeVariant('recover-flip.secbox', tamperByte(fs.readFileSync(box)));
			const fail2 = decryptAttempt(key, flipped, 'recover-flip.out');
			c.equal(fail2.status, AUTH_EXIT, 'second attack is still rejected');
			const retry2 = decryptAttempt(key, box, 'recover2.out');
			c.equal(retry2.status, 0, 'next legitimate import still succeeds, proving no state pollution');
			c.equal(retry2.outBytes.equals(plain), true, 'recovered bytes remain correct after repeated failures');
		},
	},
];
