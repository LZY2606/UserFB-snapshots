import fs from 'node:fs'
import path from 'node:path'
import { build } from 'esbuild'
import { JSDOM } from 'jsdom'

const root = process.cwd()
const entry = 'packages/alpinejs/src/index.js'

let built = await build({
    bundle: true,
    format: 'iife',
    globalName: 'AlpineBundle',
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
})

const bundle = built.outputFiles[0].text

const harness = (name, template, test) => ({ name, template, test })

const scenarios = [
    harness('static-basic', `
        <div x-data="{ count: 1 }" id="a">
            <button @click="count++">Inc</button>
            <template x-teleport="#b"><span x-text="count"></span></template>
        </div>
        <div id="b"></div>
    `, `
        assert.equal(document.querySelector('#b span').textContent, '1')
        document.querySelector('button').click(); await tick()
        assert.equal(document.querySelector('#b span').textContent, '2')
    `),

    harness('static-append-prepend', `
        <div x-data="{}" id="a">
            <template x-teleport.append="#b"><span id="appended"></span></template>
            <template x-teleport.prepend="#c"><span id="prepended"></span></template>
        </div>
        <div id="b"></div>
        <div id="c"></div>
    `, `
        assert.ok(document.querySelector('#b + #appended'), 'append places after target')
        assert.ok(document.querySelector('#c').previousElementSibling.id === 'prepended', 'prepend places before target')
    `),

    harness('static-remove-template-removes-clone', `
        <div x-data="{}">
            <button @click="$refs.t.remove()">Remove</button>
            <template x-teleport="#b" x-ref="t"><h1>hi</h1></template>
        </div>
        <div id="b"></div>
    `, `
        assert.ok(document.querySelector('#b h1'))
        document.querySelector('button').click(); await tick()
        assert.ok(! document.querySelector('#b h1'), 'clone removed with template')
    `),

    harness('static-multiple-and-events', `
        <div x-data="{ count: 1 }" id="a">
            <template x-teleport="#b" @click="count++">
                <h1 x-text="count"></h1>
            </template>
        </div>
        <div id="b"></div>
    `, `
        assert.equal(document.querySelector('#b h1').textContent, '1')
        document.querySelector('#b h1').click(); await tick()
        assert.equal(document.querySelector('#b h1').textContent, '2', 'forwarded click increments')
    `),

    harness('static-multiple-teleports', `
        <div x-data="{ count: 1 }" id="a">
            <button @click="count++">Inc</button>
            <template x-teleport="#b"><h1 x-text="count"></h1></template>
            <template x-teleport="#b"><h2 x-text="count + 1"></h2></template>
        </div>
        <div id="b"></div>
    `, `
        assert.equal(document.querySelector('#b h1').textContent, '1')
        assert.equal(document.querySelector('#b h2').textContent, '2')
        document.querySelector('button').click(); await tick()
        assert.equal(document.querySelector('#b h1').textContent, '2')
        assert.equal(document.querySelector('#b h2').textContent, '3')
    `),

    harness('x-if-immediate-cleanup', `
        <div x-data="{ show: true, shown: 'original' }">
            <span id="shown" x-text="shown"></span>
            <template x-if="show">
                <div>
                <template x-teleport="#target">
                    <button id="rm" x-data="{
                        init() { this.shown = 'cloned' },
                        destroy() { this.shown = 'destroyed' }
                    }" @click="show = false">remove</button>
                </template>
                </div>
            </template>
            <section id="target"></section>
        </div>
    `, `
        await tick()
        assert.equal(document.querySelector('#target').textContent, 'remove')
        assert.equal(document.querySelector('#shown').textContent, 'cloned')
        document.querySelector('#rm').click(); await tick()
        assert.equal(document.querySelector('#target').textContent, '')
        assert.ok(! document.querySelector('#rm'), 'clone removed')
        assert.equal(document.querySelector('#shown').textContent, 'destroyed')
    `),

    harness('structural-order-through-teleport', `
        <div x-data="{ user: { items: ['one', 'two'] } }">
            <button @click="user = null">Log out</button>
            <template x-if="user">
                <div>
                    <template x-teleport="#target">
                        <div>
                            <template x-for="item in user.items" :key="item">
                                <span x-text="item"></span>
                            </template>
                        </div>
                    </template>
                </div>
            </template>
        </div>
        <section id="target"></section>
    `, `
        assert.equal(document.querySelectorAll('#target span').length, 2)
        document.querySelector('button').click(); await tick()
        assert.equal(document.querySelectorAll('#target span').length, 0, 'items removed')
    `),

    harness('refs-root-id-scope', `
        <div x-data="{ count: 1 }" id="a" x-id="['foo']">
            <button @click="$refs.count.remove()">Remove</button>
            <h1 id="rootid" x-text="$root.id"></h1>
            <h2 id="idscope" x-text="$id('foo')"></h2>
            <template x-teleport="#b">
                <h1 x-text="count" x-ref="count"></h1>
            </template>
        </div>
        <div id="b"></div>
    `, `
        assert.ok(document.querySelector('#b h1'))
        assert.equal(document.querySelector('#rootid').textContent, 'a')
        assert.equal(document.querySelector('#idscope').textContent, 'foo-1')
        document.querySelector('button').click(); await tick()
        assert.ok(! document.querySelector('#b h1'), '$refs removal works')
    `),

    harness('conditional-init-inside-teleport', `
        <div x-data="{ show: false }" id="a">
            <button @click="show = true">Show</button>
            <template x-teleport="#b">
                <div>
                    <template x-if="show">
                        <p x-text="'Teleport content initialised'">waiting</p>
                    </template>
                </div>
            </template>
        </div>
        <div id="b"></div>
    `, `
        assert.ok(! document.querySelector('#b p'))
        document.querySelector('button').click(); await tick()
        assert.equal(document.querySelector('#b p').textContent, 'Teleport content initialised')
    `),

    harness('dynamic-moves-preserving-state', `
        <div x-data="{ wide: true, inits: 0, destroys: 0 }">
            <button @click="wide = ! wide">Toggle</button>
            <template x-teleport.dynamic="wide ? '#sidebar' : '#footer'">
                <div x-data="{ label: 'panel', init() { inits++ }, destroy() { destroys++ } }">
                    <input x-model="label">
                    <span x-text="label"></span>
                </div>
            </template>
            <span id="inits" x-text="inits"></span>
            <span id="destroys" x-text="destroys"></span>
        </div>
        <aside id="sidebar"></aside>
        <footer id="footer"></footer>
    `, `
        assert.ok(document.querySelector('#sidebar span'), 'starts in sidebar')
        assert.ok(! document.querySelector('#footer span'), 'not in footer')

        // Simulate typing into the input.
        let input = document.querySelector('#sidebar input')
        input.value = 'changed'
        input.dispatchEvent(new Event('input', { bubbles: true }))
        await tick()
        assert.equal(document.querySelector('#sidebar span').textContent, 'changed')

        document.querySelector('button').click(); await tick()
        assert.ok(! document.querySelector('#sidebar span'), 'left sidebar')
        assert.equal(document.querySelector('#footer span').textContent, 'changed')
        assert.equal(document.querySelector('#footer input').value, 'changed')

        document.querySelector('button').click(); await tick()
        assert.equal(document.querySelector('#sidebar span').textContent, 'changed')
        assert.equal(document.querySelector('#sidebar input').value, 'changed')

        assert.equal(document.querySelector('#inits').textContent, '1', 'init ran exactly once')
        assert.equal(document.querySelector('#destroys').textContent, '0', 'destroy never ran')
    `),

    harness('dynamic-parks-when-host-missing', `
        <div x-data="{ count: 1 }">
            <button id="remove" @click="document.querySelector('#host').remove()">Remove Host</button>
            <button id="add" @click="document.querySelector('#root').insertAdjacentHTML('beforeend', '<section id=host></section>')">Add Host</button>
            <button id="inc" @click="count++">Inc</button>
            <template x-teleport.dynamic="'#host'">
                <div x-data="{ local: 'kept' }">
                    <span x-text="count"></span>
                    <i x-text="local"></i>
                </div>
            </template>
        </div>
        <section id="host"></section>
    `, `
        assert.equal(document.querySelector('#host span').textContent, '1')
        document.querySelector('#remove').click(); await tick()
        assert.ok(! document.querySelector('#host'), 'host gone')
        assert.ok(! document.querySelector('#root span'), 'panel not visible anywhere in root')

        // Reactivity continues while parked.
        document.querySelector('#inc').click(); await tick()
        document.querySelector('#inc').click(); await tick()

        document.querySelector('#add').click(); await tick()
        assert.equal(document.querySelector('#host span').textContent, '3', 'reactive updates survived parking')
        assert.equal(document.querySelector('#host i').textContent, 'kept', 'local x-data survived parking')
    `),

    harness('rescue-when-alpine-host-destroyed', `
        <div x-data="{ show: true, count: 1 }">
            <button id="toggle" @click="show = ! show">Toggle Host</button>
            <button id="inc" @click="count++">Inc</button>
            <template x-if="show">
                <section id="host" x-data="{}"></section>
            </template>
            <template x-teleport="#host">
                <div x-data="{ local: 'kept' }">
                    <span x-text="count"></span>
                    <i x-text="local"></i>
                </div>
            </template>
        </div>
    `, `
        assert.equal(document.querySelector('#host span').textContent, '1')
        document.querySelector('#toggle').click(); await tick()
        assert.ok(! document.querySelector('#host'), 'host destroyed')
        document.querySelector('#inc').click(); await tick()
        document.querySelector('#toggle').click(); await tick()
        assert.equal(document.querySelector('#host span').textContent, '2', 'clone rescued into new host with state')
        assert.equal(document.querySelector('#host i').textContent, 'kept')
    `),

    harness('template-removal-releases-parked-panel', `
        <div x-data="{ show: true }">
            <button id="remove-host" @click="document.querySelector('#host').remove()">Remove Host</button>
            <button id="remove-template" @click="show = false">Remove Template</button>
            <template x-if="show">
                <div>
                    <template x-teleport.dynamic="'#host'">
                        <h1>panel</h1>
                    </template>
                </div>
            </template>
        </div>
        <section id="host"></section>
    `, `
        assert.ok(document.querySelector('#host h1'))
        document.querySelector('#remove-host').click(); await tick()
        assert.ok(! document.querySelector('#host'))
        assert.ok(document.querySelector('[data-teleport-target]'), 'panel parked, still alive')
        document.querySelector('#remove-template').click(); await tick()
        assert.ok(! document.querySelector('[data-teleport-target]'), 'panel released with template')

        document.querySelector('#root').insertAdjacentHTML('beforeend', '<section id="host"></section>')
        await tick(150)
        assert.ok(! document.querySelector('[data-teleport-target]'), 'panel not resurrected')
    `),

    harness('nested-teleport-event-forwarding', `
        <div x-data="{ wide: true, outer: 0 }">
            <button @click="wide = ! wide">Toggle</button>
            <template x-teleport.dynamic="wide ? '#one' : '#two'" @bump-outer="outer++">
                <div x-data="{ inner: 0 }">
                    <span id="outer-count" x-text="outer" @click="$dispatch('bump-outer')"></span>
                    <template x-teleport="#nested" @bump-inner="inner++">
                        <em id="inner-count" x-text="inner" @click="$dispatch('bump-inner')"></em>
                    </template>
                </div>
            </template>
        </div>
        <section id="one"></section>
        <section id="two"></section>
        <section id="nested"></section>
    `, `
        assert.equal(document.querySelector('#one #outer-count').textContent, '0')
        assert.equal(document.querySelector('#nested #inner-count').textContent, '0')

        document.querySelector('#nested #inner-count').click(); await tick()
        assert.equal(document.querySelector('#nested #inner-count').textContent, '1', 'inner event reached inner scope')
        assert.equal(document.querySelector('#one #outer-count').textContent, '0', 'outer untouched')

        document.querySelector('#one #outer-count').click(); await tick()
        assert.equal(document.querySelector('#one #outer-count').textContent, '1', 'outer event reached outer scope')
        assert.equal(document.querySelector('#nested #inner-count').textContent, '1', 'inner untouched')

        document.querySelector('button').click(); await tick()
        assert.equal(document.querySelector('#two #outer-count').textContent, '1', 'moved to second host')

        document.querySelector('#nested #inner-count').click(); await tick()
        assert.equal(document.querySelector('#nested #inner-count').textContent, '2', 'inner forwarding still works after move')
        assert.equal(document.querySelector('#two #outer-count').textContent, '1')
    `),

    harness('dynamic-invalid-selector-does-not-throw', `
        <div x-data="{ sel: '???invalid[' }">
            <button @click="sel = '#host'">Fix</button>
            <template x-teleport.dynamic="sel">
                <h1>panel</h1>
            </template>
        </div>
        <section id="host"></section>
    `, `
        await tick()
        document.querySelector('button').click(); await tick()
        assert.ok(document.querySelector('#host h1'), 'recovers once selector becomes valid')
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
    let warns = []

    // Surface window errors and console warnings as test output...
    window.addEventListener('error', e => errors.push(e.message))
    window.console.warn = (...args) => warns.push(args.join(' '))
    window.console.error = (...args) => errors.push(args.join(' '))

    window.eval(bundle)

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
        window.AlpineBundle.default.start()
        await new Promise(r => setTimeout(r, 30))
        await testFn()
        await new Promise(r => setTimeout(r, 30))

        if (errors.length) throw Error('window errors: ' + errors.join(' | '))

        console.log('PASS ' + s.name + (warns.length ? ' (warns: ' + warns.join(' | ') + ')' : ''))
    } catch (e) {
        failed++
        console.log('FAIL ' + s.name + ': ' + (e.stack || e).split('\n').slice(0, 4).join('\n     '))
        if (warns.length) console.log('     warns: ' + warns.join(' | '))
    }

    window.close()
}

process.exitCode = failed ? 1 : 0
console.log(failed ? failed + ' scenario(s) failed' : 'ALL SCENARIOS PASSED')
