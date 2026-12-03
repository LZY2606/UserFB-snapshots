// Contracts for the opt-in history form-state restoration feature.
//
// Drives the real Turbo session (Visit, PageView, SnapshotCache, History and
// the restoration render path) against the fixture page
// task_support/form_state_page.html inside jsdom. The fixture's mock server
// answers every "network" visit from memory, so the same URL can be visited
// repeatedly with different unsubmitted input.
//
// Run with: node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs
import { existsSync, mkdtempSync, readFileSync, readdirSync, statSync } from "node:fs"
import { tmpdir } from "node:os"
import path from "node:path"
import { createRequire } from "node:module"
import { fileURLToPath } from "node:url"
import { spawnSync } from "node:child_process"

const root = path.resolve(fileURLToPath(new URL("..", import.meta.url)))

function loadJsdom() {
  // jsdom is CommonJS, so it must load from a path the transpile loader
  // ignores (task_support/vendor/...), otherwise its require() calls break.
  const require = createRequire(import.meta.url)
  const candidates = [
    path.join(root, "task_support", "vendor", "node_modules", "jsdom")
  ]
  for (const candidate of candidates) {
    if (existsSync(candidate)) return require(candidate)
  }
  const install = spawnSync("npm", ["install", "--prefix", path.join(root, "task_support", "vendor"),
    "--no-save", "--no-audit", "--no-fund", "jsdom"], {
    cwd: root,
    stdio: "inherit"
  })
  if (install.status != 0) throw new Error("jsdom is required to run the form-state contracts")
  return require(path.join(root, "task_support", "vendor", "node_modules", "jsdom"))
}

function installGlobals(window) {
  const { document } = window
  const copied = [
    "window", "document", "location", "history", "customElements", "CSS",
    "Node", "NodeList", "Element", "HTMLElement", "HTMLBodyElement", "HTMLFormElement",
    "HTMLInputElement", "HTMLTextAreaElement", "HTMLSelectElement", "HTMLAnchorElement",
    "HTMLScriptElement", "HTMLTemplateElement", "DocumentFragment",
    "Event", "CustomEvent", "MouseEvent", "FocusEvent", "KeyboardEvent",
    "MutationObserver", "DOMParser", "FormData", "File"
  ]
  for (const name of copied) {
    if (window[name] !== undefined) globalThis[name] = window[name]
  }
  globalThis.addEventListener = window.addEventListener.bind(window)
  globalThis.removeEventListener = window.removeEventListener.bind(window)
  globalThis.dispatchEvent = window.dispatchEvent.bind(window)
  globalThis.requestAnimationFrame = window.requestAnimationFrame.bind(window)
  globalThis.cancelAnimationFrame = window.cancelAnimationFrame.bind(window)

  if (!window.matchMedia) {
    window.matchMedia = (media) => ({
      matches: false,
      media,
      addEventListener() {},
      removeEventListener() {},
      addListener() {},
      removeListener() {}
    })
  }
  if (!window.IntersectionObserver) {
    window.IntersectionObserver = class IntersectionObserver {
      observe() {}
      unobserve() {}
      disconnect() {}
    }
  }
  globalThis.IntersectionObserver = window.IntersectionObserver
  if (!window.Element.prototype.scrollIntoView) {
    window.Element.prototype.scrollIntoView = function () {}
  }
  window.scrollTo = () => {}
  window.Response = window.Response || globalThis.Response
  window.Headers = window.Headers || globalThis.Headers
  try {
    Object.defineProperty(window.history, "scrollRestoration", { value: "auto", writable: true, configurable: true })
  } catch {
    // jsdom may not allow redefining history properties; Turbo guards its use.
  }
  return document
}

export default async function ({ assert, check }) {
  if (!existsSync(path.join(root, "node_modules", "idiomorph"))) {
    // The real sources import the bare "idiomorph" specifier.
    spawnSync("npm", ["install", "--no-save", "--no-audit", "--no-fund", "idiomorph@~0.8.0"], { cwd: root, stdio: "inherit" })
  }
  const { JSDOM, VirtualConsole } = loadJsdom()

  const fixtureFile = new URL("./form_state_page.html", import.meta.url)
  assert.ok(existsSync(fixtureFile), "fixture page task_support/form_state_page.html exists")
  const html = readFileSync(fixtureFile, "utf8")

  const virtualConsole = new VirtualConsole()
  const pageErrors = []
  virtualConsole.on("jsdomError", (error) => pageErrors.push(error))

  const dom = new JSDOM(html, {
    url: "http://formstate.test/form",
    runScripts: "dangerously",
    pretendToBeVisual: true,
    virtualConsole,
    beforeParse(window) {
      window.__contractsHarness = true
    }
  })
  const { window } = dom
  installGlobals(window)

  try {
    const Turbo = await import("../src/index.js")
    assert.ok(Turbo && typeof Turbo.visit == "function", "real Turbo session module loaded")
    assert.ok(Turbo.session && Turbo.session.navigator && Turbo.session.history, "real session, navigator and history")
    check(window.__formStateFixture != null, "fixture page installed its scenario harness")
    check(typeof window.fetch == "function", "fixture page installed its mock server")

    await window.__formStateFixture.run(Turbo, check)

    check(window.location.pathname == "/form", "scenario finished on the expected page")
    assert.deepEqual(pageErrors, [], "no uncaught page errors during the contracts")
  } finally {
    window.close()
  }

  // The fixture page can also run standalone in a real browser against a
  // generated bundle of the real sources; keep that bundle builder honest.
  const { buildBrowserBundle } = await import("./build_browser_bundle.mjs")
  const outDir = mkdtempSync(path.join(tmpdir(), "turbo-build-"))
  const written = buildBrowserBundle(path.join(root, "src"), outDir)
  check(written.length > 50, "browser bundle rewrites the real source tree")
  check(existsSync(path.join(outDir, "index.js")), "browser bundle has an entry point")
  check(existsSync(path.join(outDir, "idiomorph-stub.js")), "browser bundle stubs the idiomorph dependency")
  check(existsSync(path.join(outDir, "core", "drive", "form_state.js")), "browser bundle includes the form-state module")
  const leftover = []
  const scan = (dir) => {
    for (const entry of readdirSync(dir)) {
      const full = path.join(dir, entry)
      if (statSync(full).isDirectory()) {
        scan(full)
      } else if (entry.endsWith(".js") && entry != "idiomorph-stub.js") {
        const source = readFileSync(full, "utf8")
        if (/(?:from\s+|import\s+)["']\.[^"']*(?<!\.js)["']/.test(source)) leftover.push(full)
      }
    }
  }
  scan(outDir)
  assert.deepEqual(leftover, [], "browser bundle has no extensionless relative imports left")
}
