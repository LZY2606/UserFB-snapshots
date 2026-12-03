import {spawnSync} from 'node:child_process'
import {existsSync, mkdtempSync, rmSync} from 'node:fs'
import {tmpdir} from 'node:os'
import {join, resolve, dirname} from 'node:path'
import {fileURLToPath, pathToFileURL} from 'node:url'
const root = resolve(dirname(fileURLToPath(import.meta.url)), '..')
const mode = process.argv[2]
if (!['baseline', 'target'].includes(mode)) throw Error('Use baseline or target')
const target = join(root, mode === 'target' ? 'tests/annotation-anchors.mjs' : 'task_support/baseline.mjs')
if (!existsSync(target)) throw Error('Missing test module: ' + target)
const chrome = process.env.CHROME_BIN || [
    '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
    '/usr/bin/chromium', '/usr/bin/chromium-browser', '/usr/bin/google-chrome',
].find(existsSync)
if (!chrome || !existsSync(chrome)) throw Error('Set CHROME_BIN to Chrome/Chromium')
const profile = mkdtempSync(join(tmpdir(), 'reader-check-'))
try {
    const url = pathToFileURL(join(root, 'task_support/runner.html'))
    url.searchParams.set('mode', mode)
    const run = spawnSync(chrome, ['--headless', '--no-sandbox', '--disable-gpu',
        '--no-first-run', '--no-default-browser-check', '--disable-background-networking',
        '--allow-file-access-from-files', '--user-data-dir=' + profile,
        '--virtual-time-budget=12000', '--dump-dom', url.href],
        {encoding: 'utf8', timeout: 45000, maxBuffer: 4 * 1024 * 1024})
    if (run.error) throw run.error
    const match = run.stdout?.match(/data-result="([A-Za-z0-9+/=]+)"/)
    if (!match) throw Error('Browser did not finish: status=' + run.status + ' signal=' + run.signal + '\n' + run.stderr?.slice(-1600))
    const result = JSON.parse(Buffer.from(match[1], 'base64').toString('utf8'))
    console.log(JSON.stringify(result))
    if (!result.ok || run.status !== 0) process.exitCode = 1
    else console.log(mode === 'baseline' ? 'BASELINE_PASS' : 'ANNOTATION_ANCHORS_PASS')
} finally { rmSync(profile, {recursive: true, force: true}) }
