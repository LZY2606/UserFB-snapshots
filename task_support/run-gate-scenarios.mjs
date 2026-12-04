/**
 * Bundles task_support/gate-scenarios/entry.mjs with esbuild and runs it in Node.
 *
 * The gate module imports `dispatchCustomEvent` from `src/utils/dom.ts`, which transitively pulls
 * the Svelte UI stack (not needed for the headless coordinator scenarios). We shim that one
 * helper here; the real element + DOM integration is covered by the vitest browser suite.
 *
 * Usage: node task_support/run-gate-scenarios.mjs
 */
import fs from 'node:fs';
import path from 'node:path';
import { spawnSync } from 'node:child_process';
import { build } from 'esbuild';

const root = process.cwd();
const entry = path.join(root, 'task_support/gate-scenarios/entry.mjs');
const outDir = path.join(root, 'task_support/.gate');
const outFile = path.join(outDir, 'gate-scenarios.mjs');

fs.mkdirSync(outDir, { recursive: true });

const domShimPlugin = {
    name: 'filepond-dom-shim',
    setup(build) {
        // Match the relative `.../utils/dom.js` specifier used by the gate so the Svelte UI
        // stack transitively imported by the real dom helper is excluded from the Node bundle.
        build.onResolve({ filter: /(^|\/)utils\/dom\.js$/ }, () => ({
            path: 'filepond-dom-shim',
            namespace: 'filepond-dom-shim',
        }));

        build.onLoad({ filter: /.*/, namespace: 'filepond-dom-shim' }, () => ({
            loader: 'js',
            contents: `
                export function dispatchCustomEvent(element, type, options) {
                    element.dispatchEvent(new CustomEvent(type, options));
                }
                export function addListener() { return () => {}; }
            `,
        }));
    },
};

await build({
    entryPoints: [entry],
    outfile: outFile,
    bundle: true,
    format: 'esm',
    platform: 'node',
    target: 'node20',
    write: true,
    logLevel: 'warning',
    nodePaths: [path.join(root, 'task_support/node_modules')],
    define: {
        'process.env.NODE_ENV': '"development"',
        'import.meta.env.DEV': 'false',
        'import.meta.env.PROD': 'true',
    },
    // The gate's submitter checks use DOM constructor globals; provide minimal stand-ins so the
    // Node harness can use fake submitter instances that pass the instanceof checks.
    banner: {
        js: `
            globalThis.HTMLElement = class HTMLElement {};
            globalThis.HTMLButtonElement = class HTMLButtonElement extends globalThis.HTMLElement {};
            globalThis.HTMLInputElement = class HTMLInputElement extends globalThis.HTMLElement {};
            globalThis.HTMLCanvasElement = class HTMLCanvasElement extends globalThis.HTMLElement {};
            globalThis.DataTransfer = class DataTransfer {};
            globalThis.location = {
                href: 'http://localhost:3000/',
                origin: 'http://localhost:3000',
                protocol: 'http:',
                host: 'localhost:3000',
                hostname: 'localhost',
                port: '3000',
                pathname: '/',
                search: '',
                hash: '',
            };
        `,
    },
    plugins: [domShimPlugin],
});

const run = spawnSync(process.execPath, [outFile], {
    encoding: 'utf8',
    timeout: 30000,
    env: process.env,
});

process.stdout.write(run.stdout ?? '');
if (run.stderr) {
    process.stderr.write(run.stderr);
}

if (run.error) {
    console.error(run.error);
    process.exit(1);
}

process.exit(run.status ?? 1);
