// app.js - SecBox browser front-end.
//
// Responsibilities of the browser: pick files, call the Go API, build
// byte-level attack samples, render preview/download only after the server
// has authenticated the whole container. No cryptography runs here.

import {
	parseContainer,
	truncateTail,
	reorderChunks,
	duplicateChunk,
	spliceCrossContainers,
	tamperByte,
	assertUniqueNonces,
	FormatError,
	MAGIC,
	NONCE_SIZE,
	HEADER_LEN,
	KIND_DATA,
	KIND_MANIFEST,
} from './secbox-format.js';

// Fixed teaching sample key. It is deliberately a constant, displayed in the
// UI and documentation, and is never derived from a password.
const DEMO_KEY_HEX = '0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef';

const $ = id => document.getElementById(id);
const els = {
	keyInput: $('key-input'), keyHint: $('key-hint'),
	btnKeygen: $('btn-keygen'), btnDemoKey: $('btn-demokey'),
	encryptFile: $('encrypt-file'), btnEncrypt: $('btn-encrypt'), btnEmpty: $('btn-empty'),
	encryptResult: $('encrypt-result'),
	decryptFile: $('decrypt-file'), btnDecrypt: $('btn-decrypt'), btnClear: $('btn-clear'),
	decryptResult: $('decrypt-result'), preview: $('preview'), downloadSlot: $('download-slot'),
	btnTruncate: $('btn-attack-truncate'), btnReorder: $('btn-attack-reorder'),
	btnDuplicate: $('btn-attack-duplicate'), btnTamper: $('btn-attack-tamper'),
	spliceFile: $('splice-file'), btnSplice: $('btn-attack-splice'),
	btnEmptyAttack: $('btn-attack-empty'), btnRecovery: $('btn-recovery'),
	labTbody: $('lab-tbody'), log: $('log'), docSnippet: $('doc-snippet'),
};

// Application state. `spool` holds the ciphertext bytes currently under
// examination; every failed attempt clears it together with any plaintext.
const state = {
	keyHex: '',
	validContainer: null,   // Uint8Array of the last legitimately built container
	validName: '',
	spool: null,            // bytes currently submitted for verification
	plaintextURL: null,     // object URL, revoked on every clear/failure
};

function log(msg, kind = 'info') {
	const line = `[${new Date().toLocaleTimeString()}] ${msg}`;
	els.log.textContent += line + '\n';
	els.log.classList.remove('ok', 'err', 'warn');
	if (kind) els.log.classList.add(kind);
	els.log.scrollTop = els.log.scrollHeight;
}

function setKey(hex) {
	state.keyHex = hex.trim().toLowerCase();
	els.keyInput.value = state.keyHex;
	validateKeyUI();
}

function keyIsValid() {
	return /^[0-9a-f]{64}$/.test(state.keyHex);
}

function validateKeyUI() {
	const ok = keyIsValid();
	els.keyHint.textContent = ok
		? '合法的 32 字节 AES-256 密钥（随机生成或教学样例，非密码派生）。'
		: '需要恰好 64 个十六进制字符（32 字节）。';
	els.keyHint.className = 'hint ' + (ok ? 'ok' : 'warn');
	els.btnEncrypt.disabled = !(ok && els.encryptFile.files.length);
	els.btnEmpty.disabled = !ok;
	refreshDecryptButton();
	refreshAttackButtons();
}

function refreshDecryptButton() {
	els.btnDecrypt.disabled = !(keyIsValid() && els.decryptFile.files.length);
}

function refreshAttackButtons() {
	const have = state.validContainer !== null;
	els.btnTruncate.disabled = !have;
	els.btnReorder.disabled = !have;
	els.btnDuplicate.disabled = !have;
	els.btnTamper.disabled = !have;
	els.btnSplice.disabled = !(have && els.spliceFile.files.length);
	els.btnEmptyAttack.disabled = !keyIsValid();
	els.btnRecovery.disabled = !have || !keyIsValid();
}

// --- API calls -------------------------------------------------------------

async function apiKeygen() {
	const res = await fetch('/api/keygen', { method: 'POST' });
	const body = await res.json();
	if (!res.ok) throw new Error(body.error || 'keygen failed');
	return body.key;
}

async function apiEncrypt(file) {
	const fd = new FormData();
	fd.append('key', state.keyHex);
	fd.append('name', file.name || 'empty.bin');
	fd.append('file', file);
	const res = await fetch('/api/encrypt', { method: 'POST', body: fd });
	if (!res.ok) throw new Error((await safeError(res)));
	return new Uint8Array(await res.arrayBuffer());
}

async function apiDecrypt(bytes, name) {
	// Spool the ciphertext for the server's two-pass verification.
	state.spool = bytes;
	const fd = new FormData();
	fd.append('key', state.keyHex);
	fd.append('name', name);
	fd.append('container', new Blob([bytes], { type: 'application/octet-stream' }), name);
	const res = await fetch('/api/decrypt', { method: 'POST', body: fd });
	if (!res.ok) {
		const msg = await safeError(res);
		throw new Error(msg);
	}
	const blob = await res.blob();
	return {
		blob,
		chunks: res.headers.get('X-Secbox-Chunks'),
		total: Number(res.headers.get('X-Secbox-Total-Bytes')),
	};
}

async function safeError(res) {
	try {
		const body = await res.json();
		return body.error || `HTTP ${res.status}`;
	} catch {
		return `HTTP ${res.status}`;
	}
}

// --- Plaintext publication (only after full verification) ------------------

function clearPlaintextOutputs() {
	if (state.plaintextURL) {
		URL.revokeObjectURL(state.plaintextURL);
		state.plaintextURL = null;
	}
	els.preview.textContent = '（空）';
	els.preview.className = 'preview empty';
	els.downloadSlot.innerHTML = '';
}

// Discard spooled ciphertext and every intermediate state after a failure
// (or when the user asks). The server removes its own temp spool per request.
function clearIntermediateState(reason) {
	state.spool = null;
	clearPlaintextOutputs();
	if (reason) log(`已清除暂存密文与中间状态：${reason}`, 'warn');
}

async function publishPlaintext(blob, name, meta) {
	clearPlaintextOutputs();
	state.plaintextURL = URL.createObjectURL(blob);
	const a = document.createElement('a');
	a.href = state.plaintextURL;
	a.download = name.replace(/\.secbox$/i, '') || 'plaintext.bin';
	a.textContent = `下载明文：${a.download}（${meta.total} 字节，${meta.chunks} 块）`;
	els.downloadSlot.appendChild(a);

	const buf = new Uint8Array(await blob.slice(0, Math.min(blob.size, 4096)).arrayBuffer());
	els.preview.className = 'preview';
	els.preview.textContent = renderPreview(buf, blob.size);
}

function renderPreview(head, totalSize) {
	if (totalSize === 0) return '（合法空文件：0 字节，0 个数据块，仅含受认证的结束清单）';
	const printable = [...head].filter(b => b === 9 || b === 10 || b === 13 || (b >= 32 && b < 127)).length;
	if (printable / head.length > 0.85) {
		const text = new TextDecoder('utf-8', { fatal: false }).decode(head);
		return text + (totalSize > head.length ? '\n…（仅显示前 4 KiB 预览）' : '');
	}
	const hex = [...head.slice(0, 128)].map(b => b.toString(16).padStart(2, '0')).join(' ');
	return `二进制文件，前 128 字节：\n${hex}${totalSize > 128 ? '\n…' : ''}`;
}

// --- Lab table -------------------------------------------------------------

function labRow(name, expected, actual, ok) {
	const tr = document.createElement('tr');
	tr.innerHTML = `<td>${name}</td><td>${expected}</td><td class="${ok ? 'ok' : 'err'}">${actual}</td>`;
	els.labTbody.appendChild(tr);
}

// --- Wire up the UI --------------------------------------------------------

els.btnKeygen.addEventListener('click', async () => {
	try {
		setKey(await apiKeygen());
		log('已从 Go 端获取新的随机 32 字节密钥并显式显示。', 'ok');
	} catch (e) { log('密钥生成失败：' + e.message, 'err'); }
});

els.btnDemoKey.addEventListener('click', () => {
	setKey(DEMO_KEY_HEX);
	log('已填入固定教学样例密钥（显式常量，非密码派生）：' + DEMO_KEY_HEX, 'warn');
});
els.keyInput.addEventListener('input', () => { setKey(els.keyInput.value); });

els.encryptFile.addEventListener('change', validateKeyUI);
els.decryptFile.addEventListener('change', () => { refreshDecryptButton(); refreshAttackButtons(); });
els.spliceFile.addEventListener('change', refreshAttackButtons);

async function encryptFile(file) {
	if (!keyIsValid()) throw new Error('密钥不合法');
	const bytes = await apiEncrypt(file);
	parseContainer(bytes); // client-side framing sanity check
	const nonceCount = assertUniqueNonces(bytes);
	state.validContainer = bytes;
	state.validName = file.name || 'empty.bin';
	refreshAttackButtons();
	return { bytes, nonceCount };
}

els.btnEncrypt.addEventListener('click', async () => {
	try {
		const file = els.encryptFile.files[0];
		const { bytes, nonceCount } = await encryptFile(file);
		offerDownload(bytes, file.name + '.secbox');
		els.encryptResult.textContent =
			`容器已生成：${bytes.length} 字节，含 ${nonceCount} 个互不重复的 nonce（数据块 + 结束清单）。`;
		log(`加密成功：${file.name} → ${file.name}.secbox`, 'ok');
	} catch (e) {
		els.encryptResult.textContent = '加密失败：' + e.message;
		log('加密失败：' + e.message, 'err');
	}
});

els.btnEmpty.addEventListener('click', async () => {
	try {
		const empty = new File([new Uint8Array(0)], 'empty.txt', { type: 'text/plain' });
		const { bytes } = await encryptFile(empty);
		offerDownload(bytes, 'empty.txt.secbox');
		els.encryptResult.textContent = '空文件样本已生成：仅含 1 条受认证的结束清单记录，0 个数据块。';
		log('空文件容器已生成（带结束清单）。', 'ok');
	} catch (e) { log('空文件样本失败：' + e.message, 'err'); }
});

els.btnDecrypt.addEventListener('click', async () => {
	const file = els.decryptFile.files[0];
	if (!file) return;
	const bytes = new Uint8Array(await file.arrayBuffer());
	await attemptDecrypt(bytes, file.name, '手动导入');
});

async function attemptDecrypt(bytes, name, label) {
	try {
		const out = await apiDecrypt(bytes, name);
		await publishPlaintext(out.blob, name, { chunks: out.chunks, total: out.total });
		els.decryptResult.textContent =
			`整体验证通过（第一遍全部记录 + 结束清单认证成功），第二遍流式输出 ${out.total} 字节。`;
		els.decryptResult.className = 'result ok';
		state.spool = null;
		log(`${label}：容器被接受，明文已发布到预览区与下载口。`, 'ok');
		return true;
	} catch (e) {
		// Failure path: nothing may reach preview, download or a plaintext
		// temp file; drop the spooled ciphertext and intermediate state.
		clearIntermediateState(label + ' 被拒绝');
		els.decryptResult.textContent = '整体拒绝：' + e.message;
		els.decryptResult.className = 'result err';
		log(`${label}：${e.message}；未发布任何明文，暂存已清除。`, 'err');
		return false;
	}
}

els.btnClear.addEventListener('click', () => {
	clearIntermediateState('用户手动清空');
	els.decryptResult.textContent = '';
	els.decryptResult.className = 'result';
	log('用户清空了全部暂存密文、预览与下载对象。', 'warn');
});

function offerDownload(bytes, filename) {
	const url = URL.createObjectURL(new Blob([bytes], { type: 'application/octet-stream' }));
	const a = document.createElement('a');
	a.href = url; a.download = filename; a.textContent = '下载 ' + filename;
	els.encryptResult.appendChild(document.createElement('br'));
	els.encryptResult.appendChild(a);
	setTimeout(() => URL.revokeObjectURL(url), 60_000);
}

// --- Attack experiments ----------------------------------------------------

async function runAttack(name, expected, build) {
	try {
		const variant = build();
		const ok = await attemptDecrypt(variant, 'attack-sample.secbox', name);
		labRow(name, expected, ok ? '错误地通过验证（实现缺陷！）' : '整体拒绝，无明文发布', !ok);
	} catch (e) {
		labRow(name, expected, '构造失败：' + e.message, false);
		log(name + ' 样本构造失败：' + e.message, 'err');
	}
}

els.btnTruncate.addEventListener('click', () => runAttack(
	'删尾（缺结束清单）', '即使数据块仍有效也整体拒绝，预览/下载为空',
	() => truncateTail(state.validContainer)));

els.btnReorder.addEventListener('click', () => runAttack(
	'换块', '拒绝换序，不发布已通过认证的前缀',
	() => reorderChunks(state.validContainer)));

els.btnDuplicate.addEventListener('click', () => runAttack(
	'重复块', '连续序号被破坏，整体拒绝',
	() => duplicateChunk(state.validContainer)));

els.btnTamper.addEventListener('click', () => runAttack(
	'密文单字节翻转', 'GCM 标签认证失败，整体拒绝',
	() => tamperByte(state.validContainer)));

els.btnSplice.addEventListener('click', async () => {
	const fileB = els.spliceFile.files[0];
	if (!fileB) return;
	const bytesB = new Uint8Array(await fileB.arrayBuffer());
	await runAttack('跨容器拼块', '异容器密钥下认证失败，整体拒绝',
		() => spliceCrossContainers(state.validContainer, bytesB));
});

els.btnEmptyAttack.addEventListener('click', async () => {
	try {
		const empty = new File([new Uint8Array(0)], 'empty.txt', { type: 'text/plain' });
		const { bytes } = await encryptFile(empty);
		const ok = await attemptDecrypt(bytes, 'empty.txt.secbox', '空文件样本');
		labRow('空文件样本', '合法空文件：0 块、0 字节，但必须有受认证的结束清单',
			ok ? '接受，预览提示空文件，结束清单存在' : '错误拒绝（实现缺陷！）', ok);
	} catch (e) {
		labRow('空文件样本', '合法空文件需接受', '失败：' + e.message, false);
	}
});

els.btnRecovery.addEventListener('click', async () => {
	// Prove that prior failures left no pollution: re-import the legitimate
	// container with the same key and expect full success.
	const ok = await attemptDecrypt(state.validContainer, state.validName + '.secbox', '恢复验证');
	labRow('失败后恢复', '下一次合法导入不受任何污染',
		ok ? '合法容器被正常接受，明文正确发布' : '仍被拒绝（状态污染！）', ok);
});

// --- Documentation snippet -------------------------------------------------

els.docSnippet.textContent = [
	`容器魔数: "${MAGIC}"`,
	`每条记录 = nonce(${NONCE_SIZE} 字节随机) || kind(1) || sealedLen(uint32 BE) || GCM密文+标签`,
	`kind=0x01 数据块（${KIND_DATA}），kind=0x02 结束清单（${KIND_MANIFEST}），记录头总长 ${HEADER_LEN} 字节`,
	'数据块 AAD = SHA-256(域分隔 || 魔数 || nonce || kind || 连续序号 || 本块实际明文长度)',
	'结束清单 AAD 绑定总块数；清单明文含 总块数(uint64) 与 总明文长度(uint64)，均受 GCM 标签认证',
	'nonce 规则：每条记录独立随机 96-bit，编码器在同一容器内去重；结束清单 nonce 与任何数据块都不重复',
	'解密分两遍：先整体认证（含结束清单与 EOF），通过后才在第二遍逐块输出；失败即丢弃全部暂存与中间状态',
].join('\n');

validateKeyUI();
refreshAttackButtons();
log('前端已加载：密码学仅存在于 Go 端，浏览器只负责选文件、字节级样本构造与结果展示。');
