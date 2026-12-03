// secbox-format.js
//
// Byte-level framing parser and attack-sample builders for the SECBX100
// container. This module does NO cryptography: it only understands the public
// record layout so the browser can cut, swap and splice ciphertext. All
// encryption and authentication stays in the Go standard library behind the
// /api endpoints.
//
// Record framing (see docs/FORMAT.md):
//   magic      "SECBX100"                         (8 bytes)
//   record :=  nonce(12) kind(1) sealedLen(4 BE) sealed(sealedLen)
//   kind 0x01 = data chunk, kind 0x02 = closing manifest

export const MAGIC = 'SECBX100';
export const NONCE_SIZE = 12;
export const HEADER_LEN = NONCE_SIZE + 1 + 4; // nonce + kind + uint32 length
export const KIND_DATA = 0x01;
export const KIND_MANIFEST = 0x02;

export class FormatError extends Error {}

// Parse every record without decrypting anything.
export function parseContainer(bytes) {
	const magicBytes = new TextEncoder().encode(MAGIC);
	if (bytes.length < magicBytes.length ||
		!bytes.subarray(0, magicBytes.length).every((b, i) => b === magicBytes[i])) {
		throw new FormatError('bad magic: not a SECBX100 container');
	}
	const records = [];
	let pos = magicBytes.length;
	while (pos < bytes.length) {
		if (pos + HEADER_LEN > bytes.length) {
			throw new FormatError('truncated record header');
		}
		const start = pos;
		const nonce = bytes.subarray(pos, pos + NONCE_SIZE);
		const kind = bytes[pos + NONCE_SIZE];
		const sealedLen = new DataView(bytes.buffer, bytes.byteOffset + pos + NONCE_SIZE + 1, 4)
			.getUint32(0, false);
		const end = pos + HEADER_LEN + sealedLen;
		if (end > bytes.length) {
			throw new FormatError('truncated record body');
		}
		records.push({ start, end, kind, sealedLen, nonce: new Uint8Array(nonce) });
		pos = end;
	}
	if (records.length === 0 || records[records.length - 1].kind !== KIND_MANIFEST) {
		throw new FormatError('container has no closing manifest');
	}
	return { records };
}

function magicPrefix() {
	return new TextEncoder().encode(MAGIC);
}

function concat(parts) {
	let len = 0;
	for (const p of parts) len += p.length;
	const out = new Uint8Array(len);
	let off = 0;
	for (const p of parts) { out.set(p, off); off += p.length; }
	return out;
}

// 删尾：drop the closing manifest even though all data records still parse.
export function truncateTail(bytes) {
	const { records } = parseContainer(bytes);
	const manifestStart = records[records.length - 1].start;
	return bytes.subarray(0, manifestStart).slice();
}

// 换块：swap the first two data chunks; the manifest stays at the end.
export function reorderChunks(bytes) {
	const { records } = parseContainer(bytes);
	const data = records.filter(r => r.kind === KIND_DATA);
	if (data.length < 2) {
		throw new FormatError('need at least two data chunks to reorder');
	}
	const ordered = records.slice();
	const i0 = ordered.indexOf(data[0]);
	const i1 = ordered.indexOf(data[1]);
	ordered[i0] = data[1];
	ordered[i1] = data[0];
	return concat([magicPrefix(), ...ordered.map(r => bytes.subarray(r.start, r.end))]);
}

// 重复：duplicate a data chunk so the continuous sequence breaks.
export function duplicateChunk(bytes) {
	const { records } = parseContainer(bytes);
	const firstData = records.find(r => r.kind === KIND_DATA);
	if (!firstData) {
		throw new FormatError('container has no data chunk to duplicate');
	}
	return concat([
		magicPrefix(),
		bytes.subarray(firstData.start, firstData.end),
		...records.map(r => bytes.subarray(r.start, r.end)),
	]);
}

// 跨容器拼块：container A's opening + a data record encrypted under container
// B's key + A's own manifest. Authentication under A's key must fail.
export function spliceCrossContainers(bytesA, bytesB) {
	const a = parseContainer(bytesA);
	const b = parseContainer(bytesB);
	const aData = a.records.find(r => r.kind === KIND_DATA);
	const bData = b.records.find(r => r.kind === KIND_DATA);
	const aManifest = a.records[a.records.length - 1];
	if (!aData || !bData) {
		throw new FormatError('both containers need at least one data chunk to splice');
	}
	return concat([
		magicPrefix(),
		bytesA.subarray(aData.start, aData.end),
		bytesB.subarray(bData.start, bData.end),
		bytesA.subarray(aManifest.start, aManifest.end),
	]);
}

// 单字节篡改：flip one ciphertext byte inside a data record.
export function tamperByte(bytes) {
	const { records } = parseContainer(bytes);
	const target = records.find(r => r.kind === KIND_DATA) ?? records[0];
	const pos = target.start + HEADER_LEN;
	const out = bytes.slice();
	out[pos] ^= 0x01;
	return out;
}

// All nonces (data records + manifest) must be pairwise distinct.
export function assertUniqueNonces(bytes) {
	const { records } = parseContainer(bytes);
	const seen = new Set();
	for (const r of records) {
		const key = Array.from(r.nonce).map(b => b.toString(16).padStart(2, '0')).join('');
		if (seen.has(key)) {
			throw new FormatError('duplicate nonce detected');
		}
		seen.add(key);
	}
	return [...seen].length;
}
