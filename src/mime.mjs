// 纯 ES module，不依赖 node:*  API，浏览器与 Node 测试共用。
// 负责：CRLF 头、Base64 编码、边界防碰撞、multipart/mixed(alternative(related)) 组装与解析。

export const CRLF = '\r\n';
const encoder = new TextEncoder();
const decoderUtf8 = new TextDecoder('utf-8');
const decoderLatin1 = new TextDecoder('latin1');

const ALLOWED_TOP_HEADERS = new Set(['to', 'subject', 'mime-version', 'content-type']);
const ALLOWED_PART_HEADERS = new Set([
  'content-type', 'content-id', 'content-disposition', 'content-transfer-encoding',
]);

// ---------- 基础工具 ----------

export function toBase64(bytes) {
  if (globalThis.Buffer) return Buffer.from(bytes).toString('base64');
  let binary = '';
  const chunkSize = 0x8000;
  for (let i = 0; i < bytes.length; i += chunkSize) {
    binary += String.fromCharCode.apply(null, bytes.subarray(i, i + chunkSize));
  }
  return btoa(binary);
}

export function fromBase64(b64) {
  const clean = b64.replace(/[^A-Za-z0-9+/=]/g, '');
  if (globalThis.Buffer) return new Uint8Array(Buffer.from(clean, 'base64'));
  const binary = atob(clean);
  const out = new Uint8Array(binary.length);
  for (let i = 0; i < binary.length; i++) out[i] = binary.charCodeAt(i);
  return out;
}

// RFC 2045 要求 Base64 每行不超过 76 字符，行之间用 CRLF。
export function base64Wrapped(bytes) {
  const b64 = toBase64(bytes);
  const lines = [];
  for (let i = 0; i < b64.length; i += 76) lines.push(b64.slice(i, i + 76));
  return lines.join(CRLF);
}

export function bytesInclude(haystack, needle) {
  if (needle.length === 0 || needle.length > haystack.length) return false;
  outer: for (let i = 0; i <= haystack.length - needle.length; i++) {
    for (let j = 0; j < needle.length; j++) {
      if (haystack[i + j] !== needle[j]) continue outer;
    }
    return true;
  }
  return false;
}

function randomHex(n) {
  const buf = new Uint8Array(n);
  globalThis.crypto.getRandomValues(buf);
  return Array.from(buf, (b) => b.toString(16).padStart(2, '0')).join('');
}

// 边界串规则（RFC 2046 bchars 子集），并确保不出现在任何部件内容里。
// preferred 用于恢复场景：若首选边界与内容碰撞，则重新随机挑选。
export function chooseBoundary(contents, { preferred } = {}) {
  const isValid = (b) => typeof b === 'string' && b.length > 0 && b.length <= 70 &&
    /^[A-Za-z0-9_.:=-]+$/.test(b);
  const isSafe = (b) => {
    if (!isValid(b)) return false;
    const needle = encoder.encode(b);
    return !contents.some((c) => bytesInclude(c, needle));
  };
  if (preferred !== undefined && isSafe(preferred)) return preferred;
  for (let i = 0; i < 1000; i++) {
    const candidate = '----=_DraftBuilder_' + randomHex(12);
    if (isSafe(candidate)) return candidate;
  }
  throw new Error('无法找到不与部件内容碰撞的边界串');
}

// ---------- 头字段编码 ----------

// To/Subject 样例只用 ASCII；遇到非 ASCII 时按 RFC 2047 编码，保证头仍只含 ASCII 与 CRLF。
export function encodeHeaderText(value) {
  const s = String(value ?? '');
  if (/^[\t\x20-\x7E]*$/.test(s)) return s;
  const b64 = toBase64(encoder.encode(s));
  const words = [];
  // =?UTF-8?B? 占 10 字符，?= 占 2 字符，整体不超过 75。
  for (let i = 0; i < b64.length; i += 63) {
    words.push('=?UTF-8?B?' + b64.slice(i, i + 63) + '?=');
  }
  return words.join(CRLF + ' ');
}

export function decodeHeaderText(value) {
  const unfolded = String(value ?? '').replace(CRLF + ' ', '').replace(CRLF + '\t', '');
  return unfolded.replace(/=\?UTF-8\?B\?([^?]*)\?=/gi, (_, b64) =>
    decoderUtf8.decode(fromBase64(b64)));
}

// RFC 5987 filename* ，ASCII 后备名只保留可见 ASCII（非 ASCII 用 _ 代替）。
function dispositionFilename(name) {
  const asciiFallback = String(name).replace(/[^\x20-\x7E]/g, '_').replace(/["\\]/g, '_');
  const bytes = encoder.encode(String(name));
  let encoded = '';
  for (const b of bytes) {
    const ch = String.fromCharCode(b);
    if (/[A-Za-z0-9!#$&+\-.^_`|~]/.test(ch)) encoded += ch;
    else encoded += '%' + b.toString(16).padStart(2, '0').toUpperCase();
  }
  return `filename="${asciiFallback}"; filename*=UTF-8''${encoded}`;
}

function parseHeaderParams(rest) {
  const params = {};
  // RFC 7230 tchar：DIGIT / ALPHA / 符号。
  const re = /([A-Za-z0-9!#$%&'*+.^_`|~-]+)\s*=\s*("([^"\\]*(?:\\.[^"\\]*)*)"|[^;\s]+)/g;
  let m;
  while ((m = re.exec(rest)) !== null) {
    params[m[1].toLowerCase()] = m[3] !== undefined ? m[3].replace(/\\(.)/g, '$1') : m[2];
  }
  return params;
}

function parseContentType(raw) {
  const semi = raw.indexOf(';');
  if (semi < 0) return { mediaType: raw.trim().toLowerCase(), params: {} };
  return {
    mediaType: raw.slice(0, semi).trim().toLowerCase(),
    params: parseHeaderParams(raw.slice(semi + 1)),
  };
}

// ---------- 头块解析 ----------

function parseHeaderBlock(block) {
  const text = decoderLatin1.decode(block);
  const unfolded = text.replace(/\r\n[ \t]/g, ' ');
  const headers = [];
  for (const line of unfolded.split(CRLF)) {
    if (!line) continue;
    const colon = line.indexOf(':');
    if (colon < 0) throw new Error('无法解析的头字段行: ' + line);
    headers.push([line.slice(0, colon).toLowerCase(), line.slice(colon + 1).trim()]);
  }
  return headers;
}

function splitMultipart(bodyBytes, boundary) {
  const delim = encoder.encode('--' + boundary);
  const positions = [];
  outer: for (let i = 0; i <= bodyBytes.length - delim.length; i++) {
    for (let j = 0; j < delim.length; j++) {
      if (bodyBytes[i + j] !== delim[j]) continue outer;
    }
    positions.push(i);
  }
  if (positions.length < 2) throw new Error('multipart 缺少边界分隔符: ' + boundary);
  const parts = [];
  for (let p = 0; p < positions.length; p++) {
    const start = positions[p] + delim.length;
    let isEnd = false;
    if (bodyBytes[start] === 0x2d && bodyBytes[start + 1] === 0x2d) isEnd = true; // --
    const contentStart = start + (bodyBytes[start] === 0x0d && bodyBytes[start + 1] === 0x0a ? 2 : 0);
    const next = p + 1 < positions.length ? positions[p + 1] : bodyBytes.length;
    // 部件内容到下一个边界前的 CRLF 为止。
    let contentEnd = next;
    if (contentEnd >= 2 && bodyBytes[contentEnd - 2] === 0x0d && bodyBytes[contentEnd - 1] === 0x0a) {
      contentEnd -= 2;
    }
    if (!isEnd) parts.push(bodyBytes.subarray(contentStart, contentEnd));
  }
  return parts;
}

function parsePart(partBytes) {
  const sep = encoder.encode(CRLF + CRLF);
  let headerEnd = -1;
  outer: for (let i = 0; i <= partBytes.length - sep.length; i++) {
    for (let j = 0; j < sep.length; j++) {
      if (partBytes[i + j] !== sep[j]) continue outer;
    }
    headerEnd = i;
    break;
  }
  if (headerEnd < 0) throw new Error('部件缺少头/体分隔空行');
  const headers = parseHeaderBlock(partBytes.subarray(0, headerEnd));
  const rawBody = partBytes.subarray(headerEnd + sep.length);
  return { headers, rawBody };
}

function decodeLeaf(part) {
  const map = Object.fromEntries(part.headers);
  const cte = (map['content-transfer-encoding'] || '').toLowerCase();
  const ct = parseContentType(map['content-type'] || 'application/octet-stream');
  let bytes = part.rawBody;
  if (cte === 'base64') bytes = fromBase64(decoderLatin1.decode(bytes));
  else if (cte && cte !== '7bit' && cte !== '8bit' && cte !== 'binary') {
    throw new Error('不支持的 Content-Transfer-Encoding: ' + cte);
  }
  return { ct, bytes, map };
}

// ---------- 组装 ----------

class ChunkBuilder {
  constructor() { this.chunks = []; }
  pushText(s) { this.chunks.push(encoder.encode(s)); }
  pushBytes(b) { this.chunks.push(b); }
  toBytes() {
    const total = this.chunks.reduce((n, c) => n + c.length, 0);
    const out = new Uint8Array(total);
    let off = 0;
    for (const c of this.chunks) { out.set(c, off); off += c.length; }
    return out;
  }
}

function leafPart({ mediaType, charset, bytes, cid, disposition, extraTypeParams = {} }) {
  const head = new ChunkBuilder();
  const params = [];
  if (charset) params.push('charset=' + charset);
  for (const [k, v] of Object.entries(extraTypeParams)) params.push(`${k}="${v}"`);
  head.pushText(`Content-Type: ${mediaType}${params.length ? '; ' + params.join('; ') : ''}${CRLF}`);
  if (cid) head.pushText(`Content-ID: <${cid}>${CRLF}`);
  if (disposition) head.pushText(`Content-Disposition: ${disposition}${CRLF}`);
  head.pushText(`Content-Transfer-Encoding: base64${CRLF}`);
  head.pushText(CRLF);
  const body = encoder.encode(base64Wrapped(bytes));
  return { head: head.toBytes(), body };
}

function frameMultipart(boundary, partBlocks) {
  const out = new ChunkBuilder();
  for (const block of partBlocks) {
    out.pushText('--' + boundary + CRLF);
    out.pushBytes(block.head);
    out.pushBytes(block.body);
    out.pushText(CRLF); // 边界分隔符前的 CRLF
  }
  out.pushText('--' + boundary + '--' + CRLF);
  return out.toBytes();
}

// 从 HTML 中提取 cid: 引用（与 sanitizer 的允许字符保持一致）。
export function extractReferencedCids(html) {
  const re = /cid:([A-Za-z0-9][A-Za-z0-9._-]*)/gi;
  const found = new Set();
  let m;
  while ((m = re.exec(html)) !== null) found.add(m[1]);
  return found;
}

// state: {to, subject, textBody, htmlBody, resources:[{cid,name,mediaType,bytes,role}]}
export function buildEml(state) {
  const to = String(state.to ?? '');
  const subject = String(state.subject ?? '');
  const textBody = String(state.textBody ?? '');
  const htmlBody = String(state.htmlBody ?? '');
  const resources = (state.resources || []).map((r) => ({
    cid: String(r.cid),
    name: String(r.name),
    mediaType: String(r.mediaType || 'application/octet-stream'),
    bytes: r.bytes instanceof Uint8Array ? r.bytes : new Uint8Array(r.bytes),
    role: r.role === 'attachment' ? 'attachment' : 'inline',
  }));

  const referenced = extractReferencedCids(htmlBody);
  const inlineResources = resources.filter((r) => r.role === 'inline' && referenced.has(r.cid));
  // 未被正文引用的内联资源不丢弃，降级为 mixed 层附件。
  const attachments = [
    ...resources.filter((r) => r.role === 'attachment'),
    ...resources.filter((r) => r.role === 'inline' && !referenced.has(r.cid)),
  ];

  const textBytes = encoder.encode(textBody);
  const htmlBytes = encoder.encode(htmlBody);

  const textLeaf = leafPart({
    mediaType: 'text/plain', charset: 'UTF-8', bytes: textBytes,
  });
  const rootCid = 'root-' + randomHex(8);
  const htmlLeaf = leafPart({
    mediaType: 'text/html', charset: 'UTF-8', bytes: htmlBytes, cid: rootCid,
  });
  const imageLeaves = inlineResources.map((r) => leafPart({
    mediaType: r.mediaType,
    bytes: r.bytes,
    cid: r.cid,
    disposition: 'inline; ' + dispositionFilename(r.name),
  }));
  const attachmentLeaves = attachments.map((r) => leafPart({
    mediaType: r.mediaType,
    bytes: r.bytes,
    cid: r.cid, // 身份独立于文件名，附件也带 Content-ID，重新导入后同名资源仍可区分
    disposition: 'attachment; ' + dispositionFilename(r.name),
  }));

  // 先收集所有叶子部件的实际传输字节，再挑选不会与内容碰撞的三层边界。
  // 碰撞检查同时覆盖传输字节与解码后的原始部件内容（需求：边界串不得出现在任一部件内容中）。
  const decodedContents = [textBytes, htmlBytes, ...resources.map((r) => r.bytes)];
  const allLeafBodies = [textLeaf, htmlLeaf, ...imageLeaves, ...attachmentLeaves]
    .flatMap((p) => [p.head, p.body]);
  const bRelated = chooseBoundary([...allLeafBodies, ...decodedContents]);
  const relatedBlocks = [htmlLeaf, ...imageLeaves];
  const relatedBody = frameMultipart(bRelated, relatedBlocks);
  const relatedHead = new ChunkBuilder();
  relatedHead.pushText(
    `Content-Type: multipart/related; boundary="${bRelated}"; type="text/html"; start="<${rootCid}>"${CRLF}${CRLF}`);

  const bAlternative = chooseBoundary([
    ...allLeafBodies, relatedBody, relatedHead.toBytes(), ...decodedContents,
  ]);
  // 没有内联图片时 HTML 直接作为 alternative 的第二个部件，省去单层 related。
  const alternativeBlocks = inlineResources.length > 0
    ? [textLeaf, { head: relatedHead.toBytes(), body: relatedBody }]
    : [textLeaf, htmlLeaf];
  const alternativeBody = frameMultipart(bAlternative, alternativeBlocks);
  const alternativeHead = new ChunkBuilder();
  alternativeHead.pushText(`Content-Type: multipart/alternative; boundary="${bAlternative}"${CRLF}${CRLF}`);

  const bMixed = chooseBoundary([
    ...allLeafBodies, relatedBody, relatedHead.toBytes(),
    alternativeBody, alternativeHead.toBytes(), ...decodedContents,
  ]);
  const mixedBlocks = [
    { head: alternativeHead.toBytes(), body: alternativeBody },
    ...attachmentLeaves,
  ];
  const mixedBody = frameMultipart(bMixed, mixedBlocks);

  const out = new ChunkBuilder();
  // 顶层头字段限定：To、Subject、MIME-Version、Content-Type。
  out.pushText(`To: ${encodeHeaderText(to)}${CRLF}`);
  out.pushText(`Subject: ${encodeHeaderText(subject)}${CRLF}`);
  out.pushText(`MIME-Version: 1.0${CRLF}`);
  out.pushText(`Content-Type: multipart/mixed; boundary="${bMixed}"${CRLF}`);
  out.pushText(CRLF);
  out.pushBytes(mixedBody);
  return out.toBytes();
}

// ---------- 解析（只接受本构建器导出的子集）----------

function assertAllowedHeaders(headers, allowed) {
  for (const [name] of headers) {
    if (!allowed.has(name)) {
      throw new Error(`只导入本构建器导出的头字段子集，遇到不支持的头: ${name}`);
    }
  }
}

function filenameFrom(map) {
  const cd = map['content-disposition'];
  if (!cd) return undefined;
  const semi = cd.indexOf(';');
  const params = parseHeaderParams(semi < 0 ? '' : cd.slice(semi + 1));
  if (params['filename*']) {
    const raw = params['filename*'];
    const quote = raw.indexOf("''");
    const pct = quote < 0 ? raw : raw.slice(quote + 2);
    const bytes = [];
    for (let i = 0; i < pct.length; i++) {
      if (pct[i] === '%' && i + 2 < pct.length) {
        bytes.push(parseInt(pct.slice(i + 1, i + 3), 16));
        i += 2;
      } else bytes.push(pct.charCodeAt(i));
    }
    return decoderUtf8.decode(new Uint8Array(bytes));
  }
  return params.filename;
}

export function parseEml(input) {
  const bytes = input instanceof Uint8Array ? input : new Uint8Array(input);
  const headerSep = encoder.encode(CRLF + CRLF);
  let split = -1;
  outer: for (let i = 0; i <= bytes.length - headerSep.length; i++) {
    for (let j = 0; j < headerSep.length; j++) {
      if (bytes[i + j] !== headerSep[j]) continue outer;
    }
    split = i;
    break;
  }
  if (split < 0) throw new Error('缺少头/体分隔空行，可能不是本构建器导出的草稿');
  const topHeaders = parseHeaderBlock(bytes.subarray(0, split));
  assertAllowedHeaders(topHeaders, ALLOWED_TOP_HEADERS);
  const topMap = Object.fromEntries(topHeaders);
  if ((topMap['mime-version'] || '').trim() !== '1.0') throw new Error('MIME-Version 不是 1.0');
  const topCt = parseContentType(topMap['content-type'] || '');
  if (topCt.mediaType !== 'multipart/mixed' || !topCt.params.boundary) {
    throw new Error('顶层不是 multipart/mixed');
  }
  const body = bytes.subarray(split + headerSep.length);
  const mixedParts = splitMultipart(body, topCt.params.boundary);
  if (mixedParts.length < 1) throw new Error('multipart/mixed 没有部件');

  const firstPart = parsePart(mixedParts[0]);
  assertAllowedHeaders(firstPart.headers, ALLOWED_PART_HEADERS);
  const firstMap = Object.fromEntries(firstPart.headers);
  const firstCt = parseContentType(firstMap['content-type']);
  if (firstCt.mediaType !== 'multipart/alternative' || !firstCt.params.boundary) {
    throw new Error('mixed 第一个部件不是 multipart/alternative');
  }
  const altParts = splitMultipart(firstPart.rawBody, firstCt.params.boundary);
  if (altParts.length < 2) throw new Error('multipart/alternative 至少需要文本与 HTML 两个版本');

  const textPart = decodeLeaf(parsePart(altParts[0]));
  if (textPart.ct.mediaType !== 'text/plain') throw new Error('alternative 第一个部件不是 text/plain');
  const textBody = decoderUtf8.decode(textPart.bytes);

  let htmlBody = '';
  const inlineResources = [];
  const secondParsed = parsePart(altParts[1]);
  assertAllowedHeaders(secondParsed.headers, ALLOWED_PART_HEADERS);
  const secondMap = Object.fromEntries(secondParsed.headers);
  const secondCt = parseContentType(secondMap['content-type']);

  if (secondCt.mediaType === 'multipart/related') {
    if (!secondCt.params.boundary) throw new Error('multipart/related 缺少 boundary');
    const relParts = splitMultipart(secondParsed.rawBody, secondCt.params.boundary);
    if (relParts.length < 1) throw new Error('multipart/related 没有部件');
    const htmlPart = decodeLeaf(parsePart(relParts[0]));
    if (htmlPart.ct.mediaType !== 'text/html') throw new Error('related 根部件不是 text/html');
    htmlBody = decoderUtf8.decode(htmlPart.bytes);
    for (let i = 1; i < relParts.length; i++) {
      const rp = decodeLeaf(parsePart(relParts[i]));
      const cidRaw = rp.map['content-id'];
      if (!cidRaw || !/^<[^<>]+>$/.test(cidRaw.trim())) throw new Error('内联部件缺少合法 Content-ID');
      inlineResources.push({
        cid: cidRaw.trim().slice(1, -1),
        name: filenameFrom(rp.map) || cidRaw.trim().slice(1, -1),
        mediaType: rp.ct.mediaType,
        bytes: rp.bytes,
        role: 'inline',
      });
    }
  } else if (secondCt.mediaType === 'text/html') {
    htmlBody = decoderUtf8.decode(decodeLeaf(secondParsed).bytes);
  } else {
    throw new Error('alternative 第二个部件既不是 text/html 也不是 multipart/related');
  }

  const attachments = [];
  for (let i = 1; i < mixedParts.length; i++) {
    const ap = decodeLeaf(parsePart(mixedParts[i]));
    attachments.push({
      cid: ap.map['content-id'] ? ap.map['content-id'].trim().replace(/^<|>$/g, '') : undefined,
      name: filenameFrom(ap.map) || 'attachment',
      mediaType: ap.ct.mediaType,
      bytes: ap.bytes,
      role: 'attachment',
    });
  }

  return {
    to: decodeHeaderText(topMap.to || ''),
    subject: decodeHeaderText(topMap.subject || ''),
    textBody,
    htmlBody,
    resources: [...inlineResources, ...attachments],
  };
}
