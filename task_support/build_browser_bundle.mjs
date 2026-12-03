// Builds a browser-loadable ES module copy of src/: every relative import
// gets an explicit .js (or /index.js) extension and the bare "idiomorph"
// specifier is redirected to a local stub, so task_support/form_state_page.html
// can import the real Turbo sources directly in a browser:
//
//   node task_support/build_browser_bundle.mjs [outDir]
//
// The default output is task_support/turbo-build/, which the fixture page
// imports in standalone browser mode.
import { existsSync, mkdirSync, readFileSync, readdirSync, statSync, writeFileSync } from "node:fs"
import path from "node:path"
import { fileURLToPath, pathToFileURL } from "node:url"

const root = path.resolve(fileURLToPath(new URL("..", import.meta.url)))

export function buildBrowserBundle(srcDir = path.join(root, "src"), outDir = path.join(root, "task_support", "turbo-build")) {
  const files = []
  const walk = (dir) => {
    for (const entry of readdirSync(dir)) {
      const full = path.join(dir, entry)
      if (statSync(full).isDirectory()) walk(full)
      else if (entry.endsWith(".js")) files.push(full)
    }
  }
  walk(srcDir)

  const written = []
  for (const file of files) {
    const relative = path.relative(srcDir, file)
    const target = path.join(outDir, relative)
    mkdirSync(path.dirname(target), { recursive: true })
    writeFileSync(target, rewriteImports(readFileSync(file, "utf8"), file, srcDir))
    written.push(target)
  }

  const stub = "export const Idiomorph = { morph() { throw new Error(\"idiomorph is not available in the fixture bundle\") } }\n"
  writeFileSync(path.join(outDir, "idiomorph-stub.js"), stub)
  written.push(path.join(outDir, "idiomorph-stub.js"))
  return written
}

export function rewriteImports(source, file, srcDir) {
  return source.replace(/(from\s+|import\s*\(\s*|import\s+)(["'])([^"']+)\2/g, (match, prefix, quote, specifier) => {
    if (specifier == "idiomorph") {
      const relativeDir = path.relative(srcDir, path.dirname(file))
      const depth = relativeDir == "" ? 0 : relativeDir.split(path.sep).length
      return prefix + quote + "./" + "../".repeat(depth) + "idiomorph-stub.js" + quote
    }
    if (!specifier.startsWith(".")) return match
    if (/\.(?:js|mjs|cjs|json)$/.test(specifier)) return match

    const base = path.resolve(path.dirname(file), specifier)
    if (existsSync(base + ".js")) return prefix + quote + specifier + ".js" + quote
    if (existsSync(path.join(base, "index.js"))) return prefix + quote + specifier + "/index.js" + quote
    return match
  })
}

if (process.argv[1] && import.meta.url == pathToFileURL(process.argv[1]).href) {
  const written = buildBrowserBundle(undefined, process.argv[2] ? path.resolve(process.argv[2]) : undefined)
  console.log(`BUNDLE_OK files=${written.length}`)
}
