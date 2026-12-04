import { exist, haveText, haveValue, html, notExist, test } from '../../utils'

test('can use a x-teleport',
    [html`
        <div x-data="{ count: 1 }" id="a">
            <button @click="count++">Inc</button>

            <template x-teleport="#b">
                <span x-text="count"></span>
            </template>
        </div>

        <div id="b"></div>
    `],
    ({ get }) => {
        get('#b span').should(haveText('1'))
        get('button').click()
        get('#b span').should(haveText('2'))
    },
)

test('can use a x-teleport.append',
    [html`
        <div x-data="{ count: 1 }" id="a">
            <button @click="count++">Inc</button>

            <template x-teleport.append="#b">
                <span x-text="count"></span>
            </template>
        </div>

        <div id="b"></div>
    `],
    ({ get }) => {
        get('#b + span').should(haveText('1'))
        get('button').click()
        get('#b + span').should(haveText('2'))
    },
)

test('can use a x-teleport.prepend',
    [html`
        <div x-data="{ count: 1 }" id="a">
            <button @click="count++">Inc</button>

            <template x-teleport.prepend="#b">
                <span x-text="count"></span>
            </template>
        </div>

        <div id="b"></div>
    `],
    ({ get }) => {
        get('#a + span').should(haveText('1'))
        get('button').click()
        get('#a + span').should(haveText('2'))
    },
)

test('can teleport multiple',
    [html`
        <div x-data="{ count: 1 }" id="a">
            <button @click="count++">Inc</button>

            <template x-teleport="#b">
                <h1 x-text="count"></h1>
            </template>

            <template x-teleport="#b">
                <h2 x-text="count + 1"></h2>
            </template>
        </div>

        <div id="b"></div>
    `],
    ({ get }) => {
        get('#b h1').should(haveText('1'))
        get('#b h2').should(haveText('2'))
        get('button').click()
        get('#b h1').should(haveText('2'))
        get('#b h2').should(haveText('3'))
    },
)

test('teleported targets forward events to teleport source if listeners are attached',
    [html`
        <div x-data="{ count: 1 }" id="a">
            <button @click="count++">Inc</button>

            <template x-teleport="#b" @click="count++">
                <h1 x-text="count"></h1>
            </template>
        </div>

        <div id="b"></div>
    `],
    ({ get }) => {
        get('#b h1').should(haveText('1'))
        get('button').click()
        get('#b h1').should(haveText('2'))
        get('h1').click()
        get('#b h1').should(haveText('3'))
    },
)

test('removing teleport source removes teleported target',
    [html`
        <div x-data="{ count: 1 }" id="a">
            <button @click="$refs.template.remove()">Remove</button>

            <template x-teleport="#b" @click="count++" x-ref="template">
                <h1 x-text="count"></h1>
            </template>
        </div>

        <div id="b"></div>
    `],
    ({ get }) => {
        get('#b h1').should(exist())
        get('button').click()
        get('#b h1').should(notExist())
    },
)

test(
    'immediately cleans up the clone when the original template is removed',
    [
        html`
            <div x-data="{ show: true, shown: 'original' }">
                <span x-text="shown"></span>
                <template x-if="show">
                    <div>
                    <template x-teleport="#target">
                        <button x-data="{ 
                            init() { this.shown = 'cloned' }, 
                            destroy() { this.shown = 'destroyed' }
                        }" @click="show = false">remove</button>
                    </template>
                    </div>
                </template>
                <section id="target"></section>
            </div>
        `,
    ],
    ({ get }) => {
        get('section').should(haveText('remove'));
        get("button").should(exist());
        get('span').should(haveText('cloned'));
        get('button').click();
        get('section').should(haveText(''));
        get('button').should(notExist());
        get('span').should(haveText('destroyed'));
    }
);

test('structural effects retain parent-before-child order through a teleport',
    [html`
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
    `],
    ({ get }) => {
        get('#target span').should('have.length', 2)
        get('button').click()
        get('#target span').should(notExist())
    },
)

test('$refs inside teleport can be accessed outside',
    [html`
        <div x-data="{ count: 1 }" id="a">
            <button @click="$refs.count.remove()">Remove</button>

            <template x-teleport="#b">
                <h1 x-text="count" x-ref="count"></h1>
            </template>
        </div>

        <div id="b"></div>
    `],
    ({ get }) => {
        get('#b h1').should(exist())
        get('button').click()
        get('#b h1').should(notExist())
    },
)

test('$root is accessed outside teleport',
    [html`
        <div x-data="{ count: 1 }" id="a">
            <template x-teleport="#b">
                <h1 x-text="$root.id"></h1>
            </template>
        </div>

        <div id="b"></div>
    `],
    ({ get }) => {
        get('#b h1').should(exist())
        get('#b h1').should(haveText('a'))
    },
)

test('$id honors x-id outside teleport',
    [html`
        <div x-data="{ count: 1 }" id="a" x-id="['foo']">
            <h1 x-text="$id('foo')"></h1>

            <template x-teleport="#b">
                <h1 x-text="$id('foo')"></h1>
            </template>
        </div>

        <div id="b"></div>
    `],
    ({ get }) => {
        get('#b h1').should(haveText('foo-1'))
    },
)

test('conditionally added elements get initialised inside teleport',
    [html`
        <div x-data="{ show: false }" id="a">
            <button @click="show = true">Show Teleport Content</button>

            <template x-teleport="#b">
                <div>
                    <template x-if="show" >
                        <p x-text="'Teleport content initialised'">Teleport content waiting</p>
                    </template>
                </div>
            </template>
        </div>

        <div id="b"></div>
    `],
    ({ get }) => {
        get('#b p').should('not.exist')
        get('button').click()
        get('#b p').should('exist').and('have.text', 'Teleport content initialised')
    },
)

test('.target moves the same clone between reactive hosts without recreating it',
    [html`
        <div x-data="{ layout: 'wide', inits: 0, destroys: 0 }">
            <button id="go-narrow" @click="layout = 'narrow'">narrow</button>
            <button id="go-wide" @click="layout = 'wide'">wide</button>

            <aside id="sidebar"></aside>
            <footer id="footer"></footer>

            <template x-teleport.target="layout === 'wide' ? '#sidebar' : '#footer'">
                <section id="panel"
                         x-data="{ note: '', init() { inits++ }, destroy() { destroys++ } }">
                    <input id="panel-input" x-model="note" type="text">
                    <span id="panel-layout" x-text="layout"></span>
                </section>
            </template>
        </div>
    `],
    ({ get }, reload, window) => {
        get('#sidebar #panel').should(exist())

        get('#panel-input').type('keep me').should(haveValue('keep me'))

        get('#panel').then(([panel]) => {
            let firstNode = panel
            let data = window.Alpine.$data(panel)

            expect(data.inits).to.equal(1)

            get('#go-narrow').click()

            get('#footer #panel').should(exist())
            get('#sidebar #panel').should(notExist())
            get('#panel-input').should(haveValue('keep me'))
            get('#panel-layout').should(haveText('narrow'))

            get('#panel').then(([moved]) => {
                expect(moved).to.equal(firstNode)
                expect(window.Alpine.$data(moved).inits).to.equal(1)
                expect(window.Alpine.$data(moved).destroys).to.equal(0)
            })

            get('#go-wide').click()

            get('#sidebar #panel').should(exist())
            get('#footer #panel').should(notExist())
            get('#panel-input').should(haveValue('keep me'))
            get('#panel').then(([moved]) => expect(moved).to.equal(firstNode))
        })
    },
)

test('.target parks the clone while a host is missing and reattaches it when the host returns',
    [html`
        <div x-data="{ layout: 'wide', inits: 0, destroys: 0 }">
            <button id="go-narrow" @click="layout = 'narrow'">narrow</button>
            <button id="go-wide" @click="layout = 'wide'">wide</button>
            <button id="drop-sidebar" @click="$refs.sidebar.remove()">drop sidebar</button>
            <button id="restore-sidebar"
                    @click="$root.append(Object.assign(document.createElement('aside'), { id: 'sidebar' }))">restore sidebar</button>
            <button id="drop-footer" @click="$refs.footer.remove()">drop footer</button>

            <aside id="sidebar" x-ref="sidebar"></aside>
            <footer id="footer" x-ref="footer"></footer>

            <template x-teleport.target="layout === 'wide' ? '#sidebar' : '#footer'">
                <section id="panel"
                         x-data="{ note: 'parked-state', init() { inits++ }, destroy() { destroys++ } }">
                    <input id="panel-input" x-model="note" type="text">
                </section>
            </template>
        </div>
    `],
    ({ get }, reload, window) => {
        get('#sidebar #panel').should(exist())

        get('#panel').then(([panel]) => {
            let node = panel
            let data = window.Alpine.$data(panel)

            // Current host is removed entirely: park instead of destroying.
            get('#drop-sidebar').click()
            get('#panel').should(notExist())

            cy.wrap(null).then(() => {
                expect(node.isConnected).to.equal(false)
                expect(data.destroys).to.equal(0)
                expect(data.inits).to.equal(1)
                expect(data.note).to.equal('parked-state')
            })

            // A reactive selector change points at an existing host.
            get('#go-narrow').click()
            get('#footer #panel').should(exist())
            get('#panel').then(([moved]) => expect(moved).to.equal(node))
            get('#panel-input').should(haveValue('parked-state'))

            // That host disappears too, and the selector changes while parked.
            get('#drop-footer').click()
            get('#panel').should(notExist())
            get('#go-wide').click()
            get('#panel').should(notExist())

            // The matching host is reinserted: the waiting panel resumes.
            get('#restore-sidebar').click()
            get('#sidebar #panel').should(exist())
            get('#panel').then(([moved]) => {
                expect(moved).to.equal(node)
                expect(window.Alpine.$data(moved).inits).to.equal(1)
                expect(window.Alpine.$data(moved).destroys).to.equal(0)
            })
            get('#panel-input').should(haveValue('parked-state'))
        })
    },
)

test('.target waits for a host that is missing at startup',
    [html`
        <div x-data="{ sel: '#late-host' }">
            <button id="add-host"
                    @click="$root.append(Object.assign(document.createElement('div'), { id: 'late-host' }))">add host</button>

            <template x-teleport.target="sel">
                <span id="late-panel">late</span>
            </template>
        </div>
    `],
    ({ get }) => {
        get('#late-panel').should(notExist())

        get('#add-host').click()

        get('#late-host #late-panel').should(exist())
    },
)

test('.target releases the clone and its waiting logic when the template is removed',
    [html`
        <div id="root" x-data="{ layout: 'wide', destroys: 0 }">
            <button id="go-narrow" @click="layout = 'narrow'">narrow</button>
            <button id="remove-template" @click="$refs.template.remove()">remove</button>
            <button id="restore-sidebar"
                    @click="$root.append(Object.assign(document.createElement('aside'), { id: 'sidebar' }))">restore sidebar</button>
            <button id="drop-sidebar" @click="$refs.sidebar.remove()">drop sidebar</button>

            <aside id="sidebar" x-ref="sidebar"></aside>
            <footer id="footer"></footer>

            <template x-teleport.target="layout === 'wide' ? '#sidebar' : '#footer'" x-ref="template">
                <section id="panel" x-data="{ destroy() { destroys++ } }"></section>
            </template>
        </div>
    `],
    ({ get }, reload, window) => {
        get('#sidebar #panel').should(exist())

        // Park it first, then remove the template while it is waiting.
        get('#drop-sidebar').click()
        get('#panel').should(notExist())

        get('#remove-template').click()

        get('#root').then(([root]) => {
            expect(window.Alpine.$data(root).destroys).to.equal(1)
        })

        // Later selector changes and reinserted hosts must not resurrect it.
        get('#go-narrow').click()
        get('#restore-sidebar').click()
        get('#panel').should(notExist())
    },
)

test('nested teleports keep their own event scopes while the outer .target panel moves',
    [html`
        <div x-data="{ layout: 'wide', outer: 0, inner: 0 }">
            <button id="go-narrow" @click="layout = 'narrow'">narrow</button>

            <aside id="sidebar"></aside>
            <footer id="footer"></footer>
            <div id="nested-host"></div>

            <template x-teleport.target="layout === 'wide' ? '#sidebar' : '#footer'" @outer-click="outer++">
                <section id="panel">
                    <button id="outer-btn" @click="$dispatch('outer-click')">outer</button>

                    <template x-teleport="#nested-host" @inner-click="inner++">
                        <button id="inner-btn" @click="$dispatch('inner-click')">inner</button>
                    </template>
                </section>
            </template>
        </div>
    `],
    ({ get }, reload, window) => {
        get('#nested-host #inner-btn').should(exist())

        get('#inner-btn').click()
        get('#outer-btn').click()

        get('#panel').then(([panel]) => {
            let data = window.Alpine.$data(panel)

            expect(data.inner).to.equal(1)
            expect(data.outer).to.equal(1)
        })

        get('#go-narrow').click()
        get('#footer #panel').should(exist())
        get('#nested-host #inner-btn').should(exist())

        // Events still return to each template's own scope after the move.
        get('#inner-btn').click()
        get('#outer-btn').click()

        get('#panel').then(([panel]) => {
            let data = window.Alpine.$data(panel)

            expect(data.inner).to.equal(2)
            expect(data.outer).to.equal(2)
        })
    },
)

test('.target keeps working with the append and prepend placement modifiers',
    [html`
        <div x-data="{ layout: 'wide' }">
            <button id="go-narrow" @click="layout = 'narrow'">narrow</button>

            <aside id="sidebar">sidebar</aside>
            <footer id="footer">footer</footer>

            <template x-teleport.target.append="layout === 'wide' ? '#sidebar' : '#footer'">
                <span id="panel">panel</span>
            </template>
        </div>
    `],
    ({ get }) => {
        get('#sidebar + #panel').should(exist())

        get('#go-narrow').click()

        get('#footer + #panel').should(exist())
        get('#sidebar + #panel').should(notExist())
    },
)

test('responsive layout example follows the viewport without any remote service',
    [html`
        <div x-data="{
                layout: window.matchMedia('(min-width: 900px)').matches ? 'wide' : 'narrow',
            }"
            x-effect="window.matchMedia('(min-width: 900px)').addEventListener('change', e => layout = e.matches ? 'wide' : 'narrow')">

            <aside id="sidebar"></aside>
            <footer id="footer"></footer>

            <!-- Same helper panel: sidebar on wide screens, footer on narrow ones -->
            <template x-teleport.target="layout === 'wide' ? '#sidebar' : '#footer'">
                <p id="helper-panel">helper</p>
            </template>
        </div>
    `],
    ({ get }) => {
        cy.viewport(1200, 800)
        get('#sidebar #helper-panel').should(exist())

        cy.viewport(600, 800)
        get('#footer #helper-panel').should(exist())
        get('#sidebar #helper-panel').should(notExist())

        cy.viewport(1200, 800)
        get('#sidebar #helper-panel').should(exist())
        get('#footer #helper-panel').should(notExist())
    },
)
