/*
 * Builds a browser-loadable ESM tree of the PopupSession sources into
 * examples/bundle. It only transpiles TypeScript (using the vendored
 * compiler) and rewrites local specifiers (~/ and relative .ts paths);
 * the @thednp/* packages stay external and are mapped by an import map
 * inside the example HTML. No network service is required.
 *
 * Run: node examples/build.mjs
 */
import { mkdirSync, readFileSync, writeFileSync, rmSync } from "node:fs";
import { dirname, join, relative, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { createRequire } from "node:module";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const require = createRequire(import.meta.url);
const ts = require(join(root, "vendor/typescript/lib/typescript.js"));

const SRC = join(root, "src");
const OUT = join(here, "bundle");
const VENDOR = join(root, "vendor");
const ENTRIES = [
  "components/modal.ts",
  "components/dropdown.ts",
  "components/popup-session.ts",
];

// vendored ESM dependencies are inlined as well so the example works from
// file:// without an import map or any online service
const BARE_MAP = {
  "@thednp/shorty": join(
    VENDOR,
    "thednp-shorty-2.0.14/dist/index.js",
  ),
  "@thednp/event-listener": join(
    VENDOR,
    "thednp-event-listener-2.0.15/dist/index.js",
  ),
  "@thednp/position-observer": join(
    VENDOR,
    "thednp-position-observer-1.1.3/dist/index.js",
  ),
};
const vendorOut = (file) =>
  join(OUT, "vendor", file.slice(VENDOR.length + 1).replace(/dist\//, ""));

const isBare = (spec) => !spec.startsWith(".") && !spec.startsWith("~/");

const resolveLocal = (spec, fromFile) => {
  let candidate;
  if (spec.startsWith("~/")) {
    candidate = join(SRC, spec.slice(2) + ".ts");
  } else {
    const base = resolve(dirname(fromFile), spec);
    candidate = /\.[cm]?[jt]s$|\.json$/.test(base) ? base : base + ".ts";
  }
  return candidate;
};

const seen = new Set();
const queue = [...ENTRIES.map((f) => join(SRC, f))];

rmSync(OUT, { recursive: true, force: true });

const outPathFor = (file) => {
  if (file.startsWith(VENDOR)) return vendorOut(file);
  const rel = relative(SRC, file);
  const safe = rel.startsWith("..") ? rel.replace(/^(\.\.[/\\])+/, "") : rel;
  return join(OUT, safe).replace(/\.ts$/, ".js");
};

while (queue.length) {
  const file = queue.shift();
  if (seen.has(file)) continue;
  seen.add(file);

  const outFile = outPathFor(file);
  mkdirSync(dirname(outFile), { recursive: true });

  if (file.endsWith(".json")) {
    writeFileSync(outFile, readFileSync(file));
    continue;
  }

  const source = readFileSync(file, "utf8");
  const outputText = file.endsWith(".ts")
    ? ts.transpileModule(source, {
      compilerOptions: {
        target: ts.ScriptTarget.ES2022,
        module: ts.ModuleKind.ES2022,
      },
    }).outputText
    : source;

  const rewriteSpecifier = (spec) => {
    if (isBare(spec)) {
      const vendorFile = BARE_MAP[spec];
      if (!vendorFile) return spec; // unresolved bare specifier stays external
      if (!seen.has(vendorFile) && !queue.includes(vendorFile)) {
        queue.push(vendorFile);
      }
      let rel = relative(dirname(outFile), outPathFor(vendorFile));
      if (!rel.startsWith(".")) rel = "./" + rel;
      return rel;
    }
    const target = resolveLocal(spec, file);
    if (!seen.has(target) && !queue.includes(target)) queue.push(target);
    let rel = relative(dirname(outFile), outPathFor(target));
    if (!rel.startsWith(".")) rel = "./" + rel;
    return rel;
  };

  const rewritten = outputText.replace(
    /(from\s*|import\s*\(\s*|require\s*\(\s*)(["'])([^"']+)\2/g,
    (whole, prefix, quote, spec) =>
      `${prefix}${quote}${rewriteSpecifier(spec)}${quote}`,
  ).replace(
    /(\bimport\s*)(["'])([^"']+)\2/g,
    (whole, prefix, quote, spec) =>
      `${prefix}${quote}${rewriteSpecifier(spec)}${quote}`,
  );

  writeFileSync(outFile, rewritten);
}

const entry = ENTRIES.map((f, i) => {
  const names = ["Modal", "Dropdown", "PopupSession"];
  return `export { default as ${names[i]} } from "./${f.replace(/\.ts$/, ".js")}";`;
}).join("\n");
writeFileSync(join(OUT, "entry.js"), entry + "\n");

console.log(`bundle written to ${relative(root, OUT)} (${seen.size} modules)`);
console.log("entry:", relative(root, join(OUT, "entry.js")));
// surface the output URL for tooling that consumes this script
console.log(pathToFileURL(join(OUT, "entry.js")).href);
