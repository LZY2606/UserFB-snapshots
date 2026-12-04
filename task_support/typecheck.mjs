import { createRequire } from "node:module";
import { readFileSync } from "node:fs";
const require = createRequire(import.meta.url);
const ts = require("../vendor/typescript/lib/typescript.js");
const files = [
  "src/components/popup-session.ts",
  "src/components/modal.ts",
  "src/components/dropdown.ts",
  "src/util/getPopupSession.ts",
  "src/index.ts",
];
let errors = 0;
for (const f of files) {
  const r = ts.transpileModule(readFileSync(f, "utf8"), {
    compilerOptions: {
      target: ts.ScriptTarget.ES2022,
      module: ts.ModuleKind.ES2022,
      strict: true,
    },
    reportDiagnostics: true,
  });
  const diags = (r.diagnostics || []).filter((d) => d.category === 1);
  if (diags.length) {
    errors += diags.length;
    for (const d of diags) {
      console.log(f, ts.flattenDiagnosticMessageText(d.messageText, " "));
    }
  }
}
console.log("transpile diagnostics:", errors);
process.exit(errors ? 1 : 0);
