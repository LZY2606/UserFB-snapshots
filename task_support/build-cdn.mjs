// Local-only helper: build packages/alpinejs/dist/cdn.js using task_support's
// esbuild (the repo root has no node_modules in this environment)...
import path from 'node:path'
import fs from 'node:fs'
import { build } from 'esbuild'

const root = process.cwd()
const version = JSON.parse(fs.readFileSync(path.join(root, 'packages/alpinejs/package.json'), 'utf8')).version

fs.mkdirSync(path.join(root, 'packages/alpinejs/dist'), { recursive: true })

await build({
    entryPoints: [path.join(root, 'packages/alpinejs/builds/cdn.js')],
    outfile: path.join(root, 'packages/alpinejs/dist/cdn.js'),
    bundle: true,
    platform: 'browser',
    nodePaths: [path.join(root, 'task_support/node_modules')],
    define: {
        CDN: 'true',
        ALPINE_VERSION: `'${version}'`,
        'process.env.NODE_ENV': "'development'",
    },
    logLevel: 'warning',
})

console.log('built packages/alpinejs/dist/cdn.js (version ' + version + ')')
