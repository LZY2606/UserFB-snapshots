// Application checks for the one-way key chain teaching demo.
//
// Every check drives the REAL Go implementation through cmd/harness (a
// JSON-lines subprocess built from this repository); nothing here
// reimplements the protocol. Three groups are required: normal,
// counterexample, recovery. Each performs multiple c.equal / c.ok assertions.
import {spawn, spawnSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import readline from 'node:readline';
import {fileURLToPath} from 'node:url';

const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const material = JSON.parse(fs.readFileSync(path.join(repoRoot, 'materials/channel.json'), 'utf8'));

const sha256Hex = (buf) => createHash('sha256').update(buf).digest('hex');

// Build the harness binary once, outside any sandbox-dependent temp location.
const binDir = fs.mkdtempSync(path.join(os.tmpdir(), 'keychain-harness-'));
const binPath = path.join(binDir, 'harness');
const build = spawnSync('go', ['build', '-o', binPath, './cmd/harness'], {
	cwd: repoRoot,
	encoding: 'utf8',
	env: {...process.env, GOTELEMETRY: 'off'},
});
if (build.status !== 0) {
	throw new Error('harness build failed:\n' + (build.stderr || build.stdout));
}

// Harness is one long-lived subprocess per check group, talking JSON lines.
class Harness {
	constructor(tag, opts = {}) {
		this.statePath = opts.statePath || path.join(binDir, `state-${tag}.json`);
		if (!opts.keepState) fs.rmSync(this.statePath, {force: true});
		this.proc = spawn(binPath, ['-state', this.statePath], {cwd: repoRoot});
		this.proc.stderr.on('data', (d) => process.stderr.write(`[harness ${tag}] ${d}`));
		this.waiters = [];
		readline.createInterface({input: this.proc.stdout}).on('line', (line) => {
			const resolve = this.waiters.shift();
			if (resolve) resolve(JSON.parse(line));
		});
	}
	req(obj) {
		return new Promise((resolve, reject) => {
			this.waiters.push(resolve);
			this.proc.stdin.write(JSON.stringify(obj) + '\n', (err) => err && reject(err));
		});
	}
	reset() { return this.req({op: 'reset'}); }
	status() { return this.req({op: 'status'}); }
	send(id, text) { return this.req({op: 'send', id, plaintext_utf8: text}); }
	retry(id) { return this.req({op: 'retry', id}); }
	forge(index) { return this.req({op: 'forge', index}); }
	tamper(frameHex) { return this.req({op: 'tamper', frame_hex: frameHex}); }
	receive(frameHex) { return this.req({op: 'receive', frame_hex: frameHex}); }
	armFail(n) { return this.req({op: 'arm_fail', n}); }
	close() { this.proc.kill(); }
}

// Parse the teaching wire frame the same way the spec documents it.
function parseFrame(frameHex) {
	const raw = Buffer.from(frameHex, 'hex');
	return {
		channelHex: raw.subarray(0, 8).toString('hex'),
		index: Number(raw.readBigUInt64BE(8)),
		body: raw.subarray(16),
	};
}

const checks = [
	{
		// Material case "normal": index 3 arrives with a bad tag while the
		// receiver is still at index 0. Nothing may move, buffer, or leak.
		name: 'normal',
		async run(c) {
			const h = new Harness('normal');
			await h.reset();
			let st = await h.status();
			c.equal(st.next_index, 0, 'fresh receiver starts at index 0');
			c.equal(st.skipped_count, 0, 'fresh receiver has no skipped keys');
			c.equal(st.capacity, 8, 'skipped-key capacity is 8');

			const sent = [];
			for (let i = 0; i < 4; i++) {
				const r = await h.send(`m${i}`, `msg-${i}`);
				c.ok(r.ok, `seal message m${i}`);
				const frame = parseFrame(r.frame_hex);
				c.equal(frame.channelHex, material.channelIDHex, 'frame carries the 8-byte channel id');
				c.equal(frame.index, i, 'sender assigns indices from 0 in order');
				c.ok(frame.body.length >= 16, 'frame body includes the 16-byte GCM tag');
				sent.push(r);
			}

			// Tamper a GCM tag byte of the index-3 frame and deliver it.
			const bad = await h.tamper(sent[3].frame_hex);
			c.ok(bad.tampered, 'tamper op returns a modified frame');
			c.ok(bad.frame_sha256 !== sent[3].frame_sha256, 'tampered frame digest differs');
			const rejected = await h.receive(bad.frame_hex);
			c.equal(rejected.ok, false, 'tampered frame is rejected');
			c.equal(rejected.code, 'authentication_failed', 'rejection is an authentication failure');
			c.equal(rejected.plaintext_utf8, '', 'no plaintext is published for an unauthenticated frame');
			c.equal(rejected.persisted, false, 'failed authentication persists nothing');
			c.equal(rejected.next_index, 0, 'chain frontier never advanced');
			c.equal(rejected.skipped_count, 0, 'no skipped keys were cached');

			// Forged far-future index: bounded rejection without chain cycling.
			const forged = await h.forge(2 ** 40);
			const far = await h.receive(forged.frame_hex);
			c.equal(far.ok, false, 'forged huge index is rejected');
			c.equal(far.code, 'gap_too_large', 'huge gap is refused before any derivation');
			c.equal(far.next_index, 0, 'forged index did not move the chain');
			c.equal(far.skipped_count, 0, 'forged index did not populate the cache');

			// Gap of exactly 8 fits; garbage still fails auth and changes nothing.
			const edge = await h.receive((await h.forge(8)).frame_hex);
			c.equal(edge.code, 'authentication_failed', 'in-capacity forged frame reaches GCM and fails there');
			c.equal(edge.skipped_count, 0, 'speculative skipped keys are discarded on auth failure');

			// Positive path: genuine index 3 first (caching 0..2), then a late 0.
			const ok3 = await h.receive(sent[3].frame_hex);
			c.ok(ok3.ok, 'authentic index-3 frame is accepted out of order');
			c.equal(ok3.next_index, 4, 'frontier jumps to 4 after filling the gap');
			c.equal(ok3.skipped_count, 3, 'three skipped keys (0,1,2) are buffered');
			c.equal(ok3.skipped_indices, [0, 1, 2], 'buffered indices are 0,1,2');
			c.equal(ok3.plaintext_utf8, 'msg-3', 'plaintext only appears after authenticated commit');
			c.equal(ok3.plaintext_sha256, sha256Hex(Buffer.from('msg-3')), 'plaintext digest matches the teaching payload');

			const late0 = await h.receive(sent[0].frame_hex);
			c.ok(late0.ok, 'late index-0 frame authenticates against its buffered key');
			c.equal(late0.consumed_skipped, true, 'late delivery consumes a skipped key');
			c.equal(late0.advanced, false, 'late delivery does not move the frontier');
			c.equal(late0.skipped_count, 2, 'one buffered key is consumed');
			c.equal(late0.skipped_indices, [1, 2], 'remaining buffered indices are 1,2');
			h.close();
		},
	},
	{
		// Material case "counterexample": delivery order 2,0,1,0 with valid
		// tags. The first three deliver once; the final repeated 0 is refused.
		name: 'counterexample',
		async run(c) {
			const h = new Harness('counter');
			await h.reset();
			const frames = [];
			for (let i = 0; i < 3; i++) {
				frames.push(await h.send(`c${i}`, `msg-${i}`));
			}

			const r2 = await h.receive(frames[2].frame_hex);
			c.ok(r2.ok, 'index 2 delivered first');
			c.equal(r2.next_index, 3, 'frontier advances to 3');
			c.equal(r2.skipped_indices, [0, 1], 'holes 0 and 1 are buffered');

			const r0 = await h.receive(frames[0].frame_hex);
			c.ok(r0.ok, 'index 0 delivered late');
			c.equal(r0.consumed_skipped, true, 'index 0 uses its buffered skipped key');
			c.equal(r0.plaintext_utf8, 'msg-0', 'late plaintext matches');
			c.equal(r0.skipped_indices, [1], 'only index 1 stays buffered');

			const r1 = await h.receive(frames[1].frame_hex);
			c.ok(r1.ok, 'index 1 delivered last of the unique set');
			c.equal(r1.skipped_count, 0, 'buffer drains completely');

			const dup = await h.receive(frames[0].frame_hex);
			c.equal(dup.ok, false, 'repeated index 0 is rejected');
			c.equal(dup.code, 'duplicate', 'replay after consumption is a duplicate');
			c.equal(dup.plaintext_utf8, '', 'duplicate publishes no plaintext');
			c.equal(dup.next_index, 3, 'replay leaves the frontier at 3');

			// While legitimate keys are cached, an over-capacity forged gap
			// must not evict them or trigger unbounded derivation.
			const h2 = new Harness('counter2');
			await h2.reset();
			const f = [];
			for (let i = 0; i < 3; i++) f.push(await h2.send(`d${i}`, `payload-${i}`));
			const first = await h2.receive(f[2].frame_hex);
			c.equal(first.skipped_count, 2, 'two legitimate skipped keys cached');
			// nextIndex=3, remaining capacity is 6: gap 7 is refused, gap 6
			// reaches GCM and fails there without touching the real cache.
			const big = await h2.receive((await h2.forge(10)).frame_hex);
			c.equal(big.code, 'gap_too_large', 'gap 7 exceeds remaining capacity 6');
			const tight = await h2.receive((await h2.forge(9)).frame_hex);
			c.equal(tight.code, 'authentication_failed', 'gap 6 fits the cache but cannot authenticate');
			const after = await h2.status();
			c.equal(after.skipped_count, 2, 'legitimate cache survives forged frames');
			c.equal(after.skipped_indices, [0, 1], 'cached indices are untouched');
			c.equal(after.next_index, 3, 'frontier untouched by forged frames');

			// Sender rule: one logical message id owns one index and one
			// ciphertext. New payloads cannot reuse the old index; retries
			// return the exact saved bytes.
			const firstSeal = await h2.send('once', 'payload-A');
			const reuse = await h2.send('once', 'payload-B');
			c.equal(reuse.ok, false, 'reusing a logical id with a new payload is refused');
			c.equal(reuse.code, 'index_reuse_forbidden', 'index reuse is explicitly forbidden');
			const retried = await h2.retry('once');
			c.ok(retried.retry, 'retry is a separate operation');
			c.equal(retried.frame_hex, firstSeal.frame_hex, 'retry returns the original saved ciphertext');

			const retryAccept = await h2.receive(retried.frame_hex);
			c.ok(retryAccept.ok, 'retried original ciphertext authenticates');
			const replayAfter = await h2.receive((await h2.retry('once')).frame_hex);
			c.equal(replayAfter.code, 'duplicate', 'same ciphertext after consumption is a duplicate');
			h.close();
			h2.close();
		},
	},
	{
		// Material case "recovery": a persistence failure must abort the whole
		// receive; retrying the identical ciphertext later still succeeds.
		name: 'recovery',
		async run(c) {
			const h = new Harness('recovery');
			await h.reset();
			const p0 = await h.send('p0', 'persist-0');
			c.equal(fs.existsSync(h.statePath), false, 'no state file exists before the first commit');

			await h.armFail(1);
			const failed = await h.receive(p0.frame_hex);
			c.equal(failed.ok, false, 'receive fails when persistence fails');
			c.equal(failed.code, 'persistence_failed', 'failure is classified as persistence_failed');
			c.equal(failed.persisted, false, 'nothing was persisted');
			c.equal(failed.plaintext_utf8, '', 'no plaintext is published without a durable commit');
			c.equal(failed.next_index, 0, 'in-memory chain did not advance');
			c.equal(fs.existsSync(h.statePath), false, 'simulated failure leaves no state file behind');

			// Same ciphertext, now with persistence healthy again.
			const retry = await h.receive(p0.frame_hex);
			c.ok(retry.ok, 'retrying the identical ciphertext succeeds');
			c.equal(retry.persisted, true, 'retry durably commits');
			c.equal(retry.next_index, 1, 'frontier advances on retry');
			c.equal(retry.plaintext_utf8, 'persist-0', 'committed plaintext is correct');

			// Same guarantee for an out-of-order frame that would buffer keys.
			await h.reset();
			const g = [];
			for (let i = 0; i < 3; i++) g.push(await h.send(`q${i}`, `gap-${i}`));
			await h.armFail(1);
			const gapFail = await h.receive(g[2].frame_hex);
			c.equal(gapFail.code, 'persistence_failed', 'gap frame hits the simulated persistence failure');
			c.equal(gapFail.skipped_count, 0, 'speculative skipped keys are not kept');
			c.equal(gapFail.next_index, 0, 'chain stays at 0 after aborted gap receive');
			const gapOk = await h.receive(g[2].frame_hex);
			c.ok(gapOk.ok, 'same gap frame retries successfully');
			c.equal(gapOk.skipped_indices, [0, 1], 'retry buffers the two skipped keys');
			const late = await h.receive(g[0].frame_hex);
			c.ok(late.ok, 'late frame still works after the aborted attempt');
			c.equal(late.consumed_skipped, true, 'late frame consumes its buffered key');

			// Durability: a fresh process reloads the committed state and the
			// surviving skipped key remains usable.
			const persistedPath = h.statePath;
			h.close();
			const restarted = new Harness('recovery-restart', {statePath: persistedPath, keepState: true});
			const restored = await restarted.status();
			c.equal(restored.next_index, 3, 'restarted receiver reloads the frontier');
			c.equal(restored.skipped_indices, [1], 'restarted receiver reloads buffered skipped keys');
			const afterRestart = await restarted.receive(g[1].frame_hex);
			c.ok(afterRestart.ok, 'persisted skipped key decrypts the last late frame after restart');
			c.equal(afterRestart.skipped_count, 0, 'buffer drains after restart too');
			restarted.close();
		},
	},
];

export {checks};
