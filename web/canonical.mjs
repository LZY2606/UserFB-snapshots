// canonical.mjs — exact fingerprint contract shared with the Go side
// (internal/lang CanonicalText + Fingerprint). The witness binds itself to this
// hash so an edited program can never be replayed by an old witness.
//
// This module is dependency-free and runs in both the browser and Node.

export const FINGERPRINT_VERSION = 'borrow-doc-v1';

export function collapseWS(s) {
  return String(s ?? '').trim().replace(/\s+/g, ' ');
}

// Render the material document to the same canonical line format as Go.
export function canonicalText(doc) {
  const flags = Array.from(doc?.flags ?? []).sort();
  const lines = [FINGERPRINT_VERSION, 'FLAGS:' + flags.join(',')];
  writeNodes(doc?.program ?? [], 0, lines);
  return lines.join('\n') + '\n';
}

function writeNodes(nodes, depth, lines) {
  const pad = '  '.repeat(depth);
  for (const node of nodes) {
    if (typeof node === 'string') {
      lines.push(pad + collapseWS(node));
      continue;
    }
    lines.push(pad + 'if ' + collapseWS(node.if));
    lines.push(pad + 'then');
    writeNodes(node.then ?? [], depth + 1, lines);
    lines.push(pad + 'else');
    writeNodes(node.else ?? [], depth + 1, lines);
  }
}

export async function sha256Hex(text) {
  const bytes = new TextEncoder().encode(text);
  const digest = await globalThis.crypto.subtle.digest('SHA-256', bytes);
  return Array.from(new Uint8Array(digest), (b) => b.toString(16).padStart(2, '0')).join('');
}

export async function fingerprint(doc) {
  return sha256Hex(canonicalText(doc));
}

// Synchronous sha256 is not available in WebCrypto; callers that need the hash
// use the async fingerprint(). This helper exists for tests that already have
// a digest through node:crypto and want to compare canonical text only.
export function canonicalJsonHint() {
  return 'use fingerprint()';
}
