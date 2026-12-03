#!/usr/bin/env node
/**
 * Enforces the promises in the README. Run by CI on every push.
 *
 *   1. index.html parses as JavaScript
 *   2. no external subresources — nothing is fetched from anywhere
 *   3. no network APIs at all
 *   4. no browser storage beyond IndexedDB (the app's only persistence)
 *
 * If any of these fail, the project is no longer the thing it claims to be.
 */
import { readFileSync, writeFileSync, unlinkSync, existsSync } from "node:fs";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import { tmpdir } from "node:os";
import { join } from "node:path";

// fileURLToPath, not URL.pathname: on Windows the latter yields
// "/D:/My%20Stuff/index.html" — leading slash, and spaces left percent-encoded.
const FILE = fileURLToPath(new URL("../index.html", import.meta.url));

let html;
try {
  html = readFileSync(FILE, "utf8");
} catch {
  console.error(`Could not read ${FILE}`);
  console.error("Run this from the repo, with index.html one level up from tools/:");
  console.error("  node tools/verify.mjs");
  process.exit(1);
}

const fails = [];
const notes = [];
const warns = [];

/* ── 1. the script parses ─────────────────────────────────── */
const scripts = [...html.matchAll(/<script\b[^>]*>([\s\S]*?)<\/script>/gi)].map(m => m[1]);
if (scripts.length !== 1) fails.push(`expected exactly 1 <script> block, found ${scripts.length}`);

const tmp = join(tmpdir(), `carrel-check-${process.pid}.js`);
try {
  writeFileSync(tmp, scripts.join("\n"));
  execFileSync(process.execPath, ["--check", tmp], { stdio: "pipe" });
  notes.push("script parses");
} catch (e) {
  fails.push("script does not parse:\n" + (e.stderr?.toString() || e.message));
} finally {
  try { unlinkSync(tmp); } catch {}
}

/* ── 2. no external subresources ──────────────────────────── */
// XML namespace URIs are identifiers, never fetched.
const NAMESPACE = /^https?:\/\/www\.w3\.org\//;
const urls = [...html.matchAll(/https?:\/\/[^\s"'`)<>]+/g)].map(m => m[0]);
const external = urls.filter(u => !NAMESPACE.test(u));
if (external.length) fails.push("external URL(s): " + [...new Set(external)].join(", "));
else notes.push(`no external URLs (${urls.length} namespace identifier(s) allowed)`);

for (const [re, what] of [
  [/<script\b[^>]*\bsrc\s*=/i, "<script src>"],
  [/<link\b[^>]*\bhref\s*=\s*["']?(?!#)[^"'>]*\.(css|js)/i, "<link> to a stylesheet or script"],
  [/@import\b/i, "CSS @import"],
]) if (re.test(html)) fails.push("found " + what);

/* ── 3. no network APIs ───────────────────────────────────── */
for (const [re, what] of [
  [/\bfetch\s*\(/, "fetch()"],
  [/\bXMLHttpRequest\b/, "XMLHttpRequest"],
  [/\bnavigator\.sendBeacon\b/, "sendBeacon"],
  [/\bnew\s+WebSocket\b/, "WebSocket"],
  [/\bnew\s+EventSource\b/, "EventSource"],
  [/\bimport\s*\(/, "dynamic import()"],
]) if (re.test(html)) fails.push("uses " + what);
if (!fails.some(f => f.startsWith("uses "))) notes.push("no network APIs");

/* ── 4. storage discipline ────────────────────────────────── */
for (const api of ["localStorage", "sessionStorage", "document.cookie"])
  if (html.includes(api)) fails.push("uses " + api + " (IndexedDB is the only store)");
if (!html.includes("indexedDB")) fails.push("IndexedDB missing — did persistence get removed?");

/* ── 5. README images exist ───────────────────────────────── */
// A broken image in the README is the first thing a visitor sees. Warn rather
// than fail, so the repo can be pushed before the screenshots are taken.
const ROOT = fileURLToPath(new URL("../", import.meta.url));
try {
  // Strip HTML comments first — commented-out rows are staged for later,
  // not broken references.
  const readme = readFileSync(join(ROOT, "README.md"), "utf8")
    .replace(/<!--[\s\S]*?-->/g, "");
  const refs = new Set([
    ...[...readme.matchAll(/<img\b[^>]*\bsrc\s*=\s*["']([^"']+)["']/gi)].map(m => m[1]),
    ...[...readme.matchAll(/!\[[^\]]*\]\(([^)\s]+)/g)].map(m => m[1]),
  ].filter(p => !/^https?:/i.test(p)));

  const missing = [], broken = [];
  const PNG_SIG = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
  for (const p of refs) {
    const abs = join(ROOT, p);
    if (!existsSync(abs)) { missing.push(p); continue; }
    const buf = readFileSync(abs);
    // The PNG signature contains a literal CRLF at bytes 4-5, so a stray
    // line-ending conversion corrupts it here first. See .gitattributes.
    const ok =
      buf.subarray(0, 8).equals(PNG_SIG) ||
      (buf[0] === 0xff && buf[1] === 0xd8 && buf[2] === 0xff) ||   // jpeg
      buf.subarray(0, 3).toString("latin1") === "GIF" ||
      buf.subarray(0, 300).toString("latin1").includes("<svg");
    if (!ok) broken.push(`${p} — not a valid image file (corrupted?)`);
    else if (buf.length < 1024) broken.push(`${p} — only ${buf.length} bytes, looks truncated`);
  }
  if (missing.length) warns.push(`README references ${missing.length} missing image(s): ${missing.join(", ")}`);
  for (const b of broken) fails.push(b);
  if (!missing.length && !broken.length && refs.size)
    notes.push(`all ${refs.size} README image(s) present and valid`);
} catch {
  warns.push("no README.md found");
}

/* ── report ───────────────────────────────────────────────── */
const kb = (Buffer.byteLength(html) / 1024).toFixed(1);
notes.push(`single file, ${kb} KB`);

for (const n of notes) console.log("  ok   " + n);
for (const w of warns) console.warn("  warn " + w);
for (const f of fails) console.error("  FAIL " + f);

if (fails.length) {
  console.error(`\n${fails.length} check(s) failed. See CONTRIBUTING.md for why these matter.`);
  process.exit(1);
}
console.log("\nAll checks passed.");
