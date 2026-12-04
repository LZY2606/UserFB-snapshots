// Browser test runner for the Fragment tests in test/browser.tests.js.
//
//   node test/browser.mjs          run in headless Chrome
//   node test/browser.mjs --jsdom  run in jsdom (no browser needed)
//
// Chrome is looked up via CHROME_BIN or common install locations.

import child from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { rollup } from "rollup";

const root = path.join(path.dirname(fileURLToPath(import.meta.url)), "..");
const outDir = path.join(root, "test", ".browser");
const okMarker = "FRAGMENT_BROWSER_TESTS_OK";
const failMarker = "FRAGMENT_BROWSER_TESTS_FAIL";

async function runInJsdom() {
  const { JSDOM } = await import("jsdom");
  const { window } = new JSDOM("<!doctype html><body></body>");

  globalThis.document = window.document;
  globalThis.Node = window.Node;
  globalThis.CustomEvent = window.CustomEvent;

  await import("./browser.tests.js");

  return window.document.getElementById("result")?.textContent || "";
}

async function runInChrome() {
  const chrome =
    process.env.CHROME_BIN ||
    [
      "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
      "/usr/bin/chromium",
      "/usr/bin/google-chrome",
    ].find((candidate) => fs.existsSync(candidate));

  if (!chrome) {
    throw new Error(
      "No Chrome/Chromium found, set CHROME_BIN or use --jsdom",
    );
  }

  const bundle = await rollup({
    input: path.join(root, "test", "browser.tests.js"),
  });
  const {
    output: [{ code }],
  } = await bundle.generate({ format: "iife" });

  fs.mkdirSync(outDir, { recursive: true });

  const html = `<!doctype html>
<html>
  <head><meta charset="UTF-8"></head>
  <body>
    <script>window.onerror = (message) => {
      document.body.innerHTML = "<pre id=result>${failMarker} " + message + "</pre>";
    };</script>
    <script>${code}</script>
  </body>
</html>`;

  const file = path.join(outDir, "index.html");

  fs.writeFileSync(file, html);

  const run = child.spawnSync(
    chrome,
    [
      "--headless",
      "--no-first-run",
      "--no-default-browser-check",
      "--disable-background-networking",
      "--disable-component-update",
      "--disable-sync",
      "--disable-gpu",
      "--renderer-process-limit=1",
      `--user-data-dir=${path.join(outDir, "profile-" + process.pid)}`,
      "--virtual-time-budget=2000",
      "--dump-dom",
      "file://" + file,
    ],
    { encoding: "utf8", timeout: 60000, maxBuffer: 4 * 1024 * 1024 },
  );

  try {
    process.kill(-run.pid, "SIGTERM");
  } catch {
    // already gone
  }

  const dom = run.stdout || "";
  const match = dom.match(/<pre id="?result"?>([^]*?)<\/pre>/);

  if (!match) {
    throw new Error(
      `No test result in dumped DOM (Chrome could not run here?)\n${
        (run.stderr || "").slice(-1000)
      }`,
    );
  }

  return match[1]
    .replace(/&lt;/g, "<")
    .replace(/&gt;/g, ">")
    .replace(/&amp;/g, "&");
}

const result = process.argv.includes("--jsdom")
  ? await runInJsdom()
  : await runInChrome();

if (result.includes(okMarker)) {
  console.log(okMarker);
} else {
  console.error(result.includes(failMarker) ? result : `No result: ${result}`);
  process.exitCode = 1;
}
