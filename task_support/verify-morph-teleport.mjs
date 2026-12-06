import fs from 'node:fs'
import path from 'node:path'
import { build } from 'esbuild'
import { JSDOM } from 'jsdom'

const root = process.cwd()

let bundleFor = async (entry, globalName) => (await build({
    bundle: true,
    format: 'iife',
    globalName,
    platform: 'browser',
    write: false,
    nodePaths: [path.join(root, 'task_support/node_modules')],
    define: {
        'process.env.NODE_ENV': '"development"',
        'import.meta.env.DEV': 'false',
        'import.meta.env.PROD': 'true',
        'ALPINE_VERSION': '"verify"',
        'PACKAGE_VERSION': '"verify"',
    },
    entryPoints: [entry],
})).outputFiles[0].text

const alpineBundle = await bundleFor('packages/alpinejs/src/index.js', 'AlpineBundle')
const morphBundle = await bundleFor('packages/morph/src/index.js', 'MorphBundle')

const harness = (name, template, test) => ({ name, template, test })

const scenarios = [
    harness('morph-teleports', `
        <div x-data="{ count: 1 }" id="a">
            <button @click="count++">Inc</button>
            <template x-teleport="#b">
                <div>
                    <h1 x-text="count"></h1>
                    <h2>hey</h2>
                </div>
            </template>
        </div>
        <div id="b"></div>
    `, `
        let toHtml = \`
        <div x-data="{ count: 1 }" id="a">
            <button @click="count++">Inc</button>
            <template x-teleport="#b">
                <div>
                    <h1 x-text="count"></h1>
                    <h2>there</h2>
                </div>
            </template>
        </div>\`

        assert.equal(document.querySelector('h1').textContent, '1')
        document.querySelector('button').click(); await tick()
        assert.equal(document.querySelector('h1').textContent, '2')
        assert.equal(document.querySelector('h2').textContent, 'hey')

        window.Alpine.morph(document.querySelector('div#a'), toHtml)
        await tick(100)

        assert.equal(document.querySelector('h1').textContent, '2')
        assert.equal(document.querySelector('h2').textContent, 'there')
    `),

    harness('morph-teleports-no-leak', `
        <div x-data="{ count: 1 }" id="a">
            <button @click="count++">Inc</button>
            <template x-teleport="#b">
                <div>
                    <h1 x-text="count"></h1>
                </div>
            </template>
        </div>
        <div id="b"></div>
    `, `
        let toHtml = document.querySelector('div#a').outerHTML

        for (let i = 0; i < 5; i++) {
            window.Alpine.morph(document.querySelector('div#a'), toHtml)
        }
        await tick(100)

        let template = document.querySelector('template[data-teleport-template]')
        let probe = template.cloneNode(true)
        window.Alpine.cloneNode(template, probe)

        let container = probe._x_teleport.parentElement
        let siblings = container ? container.children.length : 1

        assert.equal(siblings, 1, 'no leaked detached teleport clones')
    `),

    harness('morph-teleports-with-ids', `
        <div x-data="{ count: 1 }" id="a">
            <button @click="count++">Inc</button>
            <template x-teleport="#b" id="template">
                <div>
                    <h1 x-text="count"></h1>
                    <h2>hey</h2>
                </div>
            </template>
            <div>moving placeholder</div>
        </div>
        <div id="b"></div>
    `, `
        let toHtml = \`
        <div x-data="{ count: 1 }" id="a">
            <button @click="count++">Inc</button>
            <div>moving placeholder</div>
            <template x-teleport="#b" id="template">
                <div>
                    <h1 x-text="count"></h1>
                    <h2>there</h2>
                </div>
            </template>
        </div>\`

        document.querySelector('button').click(); await tick()
        assert.equal(document.querySelector('h1').textContent, '2')

        window.Alpine.morph(document.querySelector('div#a'), toHtml)
        await tick(100)

        assert.equal(document.querySelector('h1').textContent, '2')
        assert.equal(document.querySelector('h2').textContent, 'there')
    `),
]

let failed = 0

for (let s of scenarios) {
    let dom = new JSDOM(`<!doctype html><html><body><div id="root">${s.template}</div></body></html>`, {
        pretendToBeVisual: true,
        runScripts: 'outside-only',
        url: 'http://localhost/',
    })

    let { window } = dom
    let errors = []

    window.addEventListener('error', e => errors.push(e.message))
    window.console.error = (...args) => errors.push(args.join(' '))

    window.eval(alpineBundle)
    window.eval(morphBundle)

    // Register the morph plugin like the CDN build does...
    window.Alpine = window.AlpineBundle.default
    window.Alpine.plugin(window.MorphBundle.default)

    let testFn = new window.Function(`
        return (async () => {
            const assert = {
                equal: (a, b) => { if (a !== b) throw Error('equal: ' + JSON.stringify(a) + ' != ' + JSON.stringify(b)) },
                ok: (a, msg) => { if (! a) throw Error('ok: ' + (msg || 'failed')) },
            }
            const tick = (ms = 30) => new Promise(r => setTimeout(r, ms))
            ${s.test}
        })()
    `)

    try {
        window.Alpine.start()
        await new Promise(r => setTimeout(r, 30))
        await testFn()
        await new Promise(r => setTimeout(r, 30))

        if (errors.length) throw Error('window errors: ' + errors.join(' | '))

        console.log('PASS ' + s.name)
    } catch (e) {
        failed++
        console.log('FAIL ' + s.name + ': ' + (e.stack || e).split('\n').slice(0, 4).join('\n     '))
    }

    window.close()
}

process.exitCode = failed ? 1 : 0
console.log(failed ? failed + ' scenario(s) failed' : 'ALL MORPH SCENARIOS PASSED')
