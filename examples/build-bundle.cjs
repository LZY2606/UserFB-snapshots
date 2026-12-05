// Bundles the repository's real CodeMirror source into
// examples/vendor/codemirror.bundle.js so the demo HTML can be opened
// directly from file:// without a network or build step.
//
// Run: node examples/build-bundle.cjs
const fs = require("node:fs");
const path = require("node:path");
const esbuild = require("esbuild-wasm");

const root = path.resolve(__dirname, "..");
const outDir = path.join(__dirname, "vendor");
fs.mkdirSync(outDir, { recursive: true });

const result = esbuild.buildSync({
  entryPoints: [path.join(root, "src/codemirror.js")],
  bundle: true,
  format: "iife",
  globalName: "CodeMirrorModule",
  write: false
});

const bundle = result.outputFiles[0].text +
  "\nwindow.CodeMirror = CodeMirrorModule.default;\n";
fs.writeFileSync(path.join(outDir, "codemirror.bundle.js"), bundle);
console.log("wrote", path.relative(root, path.join(outDir, "codemirror.bundle.js")),
            bundle.length, "bytes");
