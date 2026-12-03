// Bundles the repo's index.js with esbuild and runs verify/browser-scenario.js
// in headless Chrome via --dump-dom. Mirrors task_support/baseline.mjs but runs
// the full globalTabOrder verification scenario.
//
// Usage: node verify/run-browser-check.mjs [652|630]
//   652 (default): resolve tabbable from the repo's node_modules (^6.5.2)
//   630:           alias tabbable to task_support/node_modules/tabbable (6.3.0,
//                  the version pinned by task_support/package.json)
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import child from 'node:child_process';
import esbuild from '../task_support/node_modules/esbuild/lib/main.js';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(__dirname, '..');
const variant = process.argv[2] || '652';

const outDir = path.join(__dirname, '.browser');
fs.mkdirSync(outDir, { recursive: true });

const buildOptions = {
  entryPoints: [path.join(root, 'index.js')],
  bundle: true,
  format: 'iife',
  globalName: 'SeedAPI',
  platform: 'browser',
  write: false,
  define: {
    'process.env.NODE_ENV': '"development"',
    'import.meta.env.DEV': 'false',
    'import.meta.env.PROD': 'true',
    ALPINE_VERSION: '"seed"',
    PACKAGE_VERSION: '"seed"',
  },
};

if (variant === '630') {
  buildOptions.alias = {
    tabbable: path.join(root, 'task_support', 'node_modules', 'tabbable'),
  };
}

const built = await esbuild.build(buildOptions);
fs.writeFileSync(path.join(outDir, 'bundle.js'), built.outputFiles[0].text);
fs.writeFileSync(
  path.join(outDir, 'scenario.js'),
  fs.readFileSync(path.join(__dirname, 'browser-scenario.js'), 'utf8')
);
fs.writeFileSync(
  path.join(outDir, 'index.html'),
  `<!doctype html>
<html>
  <head>
    <meta charset="UTF-8" />
    <title>focus-trap globalTabOrder browser check (tabbable ${variant})</title>
  </head>
  <body>
    <script src="bundle.js"></script>
    <script src="scenario.js"></script>
  </body>
</html>
`
);

const chrome =
  process.env.CHROME_BIN ||
  [
    '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
    '/usr/bin/chromium',
    '/usr/bin/google-chrome',
  ].find((p) => fs.existsSync(p));

if (!chrome) {
  console.error('Set CHROME_BIN to an installed Chrome/Chromium executable');
  process.exit(2);
}

const run = child.spawnSync(
  chrome,
  [
    '--headless',
    '--no-first-run',
    '--no-default-browser-check',
    '--disable-background-networking',
    '--disable-component-update',
    '--disable-sync',
    '--disable-gpu',
    '--renderer-process-limit=1',
    '--user-data-dir=' + path.join(outDir, 'profile-' + process.pid),
    '--virtual-time-budget=30000',
    '--dump-dom',
    'file://' + path.join(outDir, 'index.html'),
  ],
  {
    encoding: 'utf8',
    detached: true,
    timeout: 120000,
    maxBuffer: 8 * 1024 * 1024,
  }
);

try {
  process.kill(-run.pid, 'SIGTERM');
} catch {
  /* process already exited */
}

const dom = run.stdout || '';
const match = dom.match(/<pre id="browser-check-output">([\s\S]*?)<\/pre>/);

if (!match) {
  console.error('NO_BROWSER_OUTPUT for variant', variant);
  console.error((run.stderr || '').slice(-2000));
  // Dump a fragment of the DOM for debugging.
  console.error(dom.slice(0, 2000));
  process.exit(1);
}

const output = match[1]
  .replace(/&lt;/g, '<')
  .replace(/&gt;/g, '>')
  .replace(/&amp;/g, '&')
  .replace(/&quot;/g, '"')
  .replace(/&#39;/g, "'");

console.log(`===== browser check variant tabbable-${variant} =====`);
console.log(output);

if (!output.includes('BROWSER_CHECK_OK')) {
  console.error('BROWSER_CHECK_FAILED variant', variant);
  console.error((run.stderr || '').slice(-1500));
  process.exitCode = 1;
} else {
  console.log(`BROWSER_CHECK_OK variant ${variant}`);
}
