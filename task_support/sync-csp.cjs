#!/usr/bin/env node
/*
 * Sync the CSP-safe subsystem (task_support/jsrender-csp.js) into both runtime
 * entries, jsrender.js (browser) and jsrender-node.js (Node). The embedded
 * factory body is byte-identical in the two files so both entries expose the
 * exact same CSP capability surface on the jsrender.csp object.
 *
 * Idempotent: the generated region lives between sentinel comments.
 */
"use strict";
const fs = require("node:fs");
const path = require("node:path");

const root = path.resolve(__dirname, "..");
const sourcePath = path.join(root, "task_support", "jsrender-csp.js");
const targets = [path.join(root, "jsrender.js"), path.join(root, "jsrender-node.js")];

const START = "/*CSP_EMBED_START*/";
const END = "/*CSP_EMBED_END*/";

const source = fs.readFileSync(sourcePath, "utf8");
const bodyMatch = source.match(/\/\*CSP_BODY_START\*\/([\s\S]*?)\/\*CSP_BODY_END\*\//);
if (!bodyMatch) {
  throw new Error("CSP body markers not found in " + sourcePath);
}
const body = bodyMatch[1].trim();

const block = [
  START,
  "//========================== CSP-safe offline compile / runtime ==========================",
  "// Generated from task_support/jsrender-csp.js - do not edit this region by hand.",
  "// Offline entry: $.csp.compile(markup) -> versioned JSON artifact.",
  "// Runtime entry: $.csp.loadTemplate(artifact) -> template that never calls eval/Function.",
  "$.csp = (function createJsRenderCsp($views) {",
  '"use strict";',
  body,
  "}($views));",
  END
].join("\n");

const ANCHOR = '$viewsSettings.delimiters("{{", "}}", "^");';

for (const target of targets) {
  let text = fs.readFileSync(target, "utf8");
  const sentinelRe = /\/\*CSP_EMBED_START\*\/[\s\S]*?\/\*CSP_EMBED_END\*\/\n?/;
  if (sentinelRe.test(text)) {
    text = text.replace(sentinelRe, block + "\n\n");
  } else {
    const idx = text.indexOf(ANCHOR);
    if (idx < 0) {
      throw new Error("delimiter anchor not found in " + target);
    }
    const insertAt = idx + ANCHOR.length;
    text = text.slice(0, insertAt) + "\n\n" + block + "\n" + text.slice(insertAt);
  }
  fs.writeFileSync(target, text);
  console.log("embedded CSP block in", path.relative(root, target));
}
