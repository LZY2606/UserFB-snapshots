import {spawnSync} from 'node:child_process'
import {readFileSync, existsSync} from 'node:fs'
import {fileURLToPath} from 'node:url'
import {runChecked} from './check.mjs'
const mode = process.argv[2]
if (mode === 'baseline') {
    const result = await runChecked(() => import('./baseline.mjs'), ['cfi','view'])
    console.log(JSON.stringify(result))
    if (!result.ok) process.exitCode = 1
    else console.log('BASELINE_PASS')
} else if (mode === 'target') {
    const file = new URL('../tests/annotation-anchors.mjs', import.meta.url)
    if (!existsSync(file)) throw Error('Missing tests/annotation-anchors.mjs')
    if (!readFileSync(file, 'utf8').trim()) throw Error('Empty tests/annotation-anchors.mjs')
    const run = spawnSync(process.execPath, [fileURLToPath(new URL('./browser.mjs',import.meta.url)), 'target'], {stdio:'inherit'})
    if (run.error) throw run.error
    if (run.status !== 0) process.exitCode = 1
} else throw Error('Use baseline or target')
