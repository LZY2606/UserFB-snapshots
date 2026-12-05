/**
 * Transpile src/index.ts into a single classic-script bundle for the
 * file:// browser examples (Chrome cannot import raw TypeScript and ES
 * modules from file:// are restricted without a server). The examples load
 * `auto-animate.browser.js` via a plain <script> tag and use the global
 * `window.autoAnimate`.
 *
 * Run: node examples/build-browser-lib.mjs
 * (Uses the TypeScript compiler bundled with task_support; no install.)
 */
import { createRequire } from 'node:module'
import { fileURLToPath } from 'node:url'
import path from 'node:path'
import fs from 'node:fs'

const require = createRequire(import.meta.url)
const ts = require('../task_support/typescript.cjs')
const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..')
const source = fs.readFileSync(path.join(root, 'src', 'index.ts'), 'utf8')

const { outputText } = ts.transpileModule(source, {
  fileName: 'index.ts',
  compilerOptions: {
    target: ts.ScriptTarget.ES2022,
    module: ts.ModuleKind.ESNext,
    esModuleInterop: true,
  },
})

let bundle = outputText
// Strip ESM export syntax so the output is a classic script sharing the
// global lexical scope, then expose the entry points on window.
bundle = bundle.replace(/^export\s+default\s+function\s+/m, 'function ')
bundle = bundle.replace(/^export\s+function\s+/gm, 'function ')
bundle = bundle.replace(/^export\s+const\s+/gm, 'const ')
bundle = bundle.replace(/^export\s+class\s+/gm, 'class ')
bundle = bundle.replace(/export\s*\{[^}]*\}\s*;?/g, '')
bundle += '\nwindow.autoAnimate = autoAnimate;\n'
bundle += 'window.vAutoAnimate = typeof vAutoAnimate !== "undefined" ? vAutoAnimate : undefined;\n'

const outFile = path.join(root, 'examples', 'auto-animate.browser.js')
fs.mkdirSync(path.dirname(outFile), { recursive: true })
fs.writeFileSync(outFile, bundle)
console.log(`wrote ${path.relative(root, outFile)} (${bundle.length} bytes)`)
