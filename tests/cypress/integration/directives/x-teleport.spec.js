import { exist, haveText, html, notExist, test } from '../../utils'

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

test('x-teleport.dynamic moves the same element between targets reactively without losing state',
    [html`
        <div x-data="{ wide: true, inits: 0, destroys: 0 }">
            <button @click="wide = ! wide">Toggle Layout</button>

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
    `],
    ({ get }) => {
        // Starts out in the sidebar...
        get('#sidebar span').should(haveText('panel'))
        get('#footer span').should(notExist())

        // Local x-data and input values are preserved across moves...
        get('#sidebar input').clear().type('changed')
        get('#sidebar span').should(haveText('changed'))

        get('button').click()

        get('#footer span').should(haveText('changed'))
        get('#sidebar span').should(notExist())
        get('#footer input').should('have.value', 'changed')

        // ...and back again:
        get('button').click()

        get('#sidebar span').should(haveText('changed'))
        get('#footer span').should(notExist())
        get('#sidebar input').should('have.value', 'changed')

        // Moving never re-initializes or tears down the clone...
        get('#inits').should(haveText('1'))
        get('#destroys').should(haveText('0'))
    },
)

test('x-teleport.dynamic parks the clone while its target is missing and restores it when the target returns',
    [html`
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
    `],
    ({ get }) => {
        get('#host span').should(haveText('1'))
        get('#host i').should(haveText('kept'))

        // Remove the host entirely: the panel is parked, not destroyed...
        get('button#remove').click()
        get('#host').should(notExist())

        // Reactivity keeps working while parked (no target, no errors)...
        get('button#inc').click()
        get('button#inc').click()

        // Re-insert a fresh target: the same clone moves into it, state intact...
        get('button#add').click()
        get('#host span').should(haveText('3'))
        get('#host i').should(haveText('kept'))
    },
)

test('teleported content survives its Alpine-managed host being destroyed and waits for a new one',
    [html`
        <div x-data="{ show: true, count: 1 }">
            <button @click="show = ! show">Toggle Host</button>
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
    `],
    ({ get }) => {
        get('#host span').should(haveText('1'))

        // The host is destroyed (it has x-data, so Alpine tears its tree down)...
        get('button').first().click()
        get('#host').should(notExist())

        get('button#inc').click()

        // A brand new host appears: the original clone is rescued into it...
        get('button').first().click()
        get('#host span').should(haveText('2'))
        get('#host i').should(haveText('kept'))
    },
)

test('removing a dynamic teleport template releases the panel even while it is parked',
    [html`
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
    `],
    ({ get }) => {
        get('#host h1').should(exist())

        // Park the panel by removing its host...
        get('button#remove-host').click()
        get('#host').should(notExist())

        // Destroying the template releases the parked panel for good...
        get('button#remove-template').click()
        get('[data-teleport-target]').should(notExist())

        // A target appearing afterwards does NOT resurrect the panel...
        cy.get('#root').then(([el]) => {
            el.insertAdjacentHTML('beforeend', '<section id="host"></section>')
        })
        cy.wait(100)
        get('#host h1').should(notExist())
        get('[data-teleport-target]').should(notExist())
    },
)

test('nested teleports keep forwarding events to their own template scopes after moving',
    [html`
        <div x-data="{ wide: true, outer: 0 }">
            <button @click="wide = ! wide">Toggle Layout</button>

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
    `],
    ({ get }) => {
        get('#one #outer-count').should(haveText('0'))
        get('#nested #inner-count').should(haveText('0'))

        // Events from each teleported clone reach their own template's scope...
        get('#nested #inner-count').click()
        get('#nested #inner-count').should(haveText('1'))
        get('#one #outer-count').should(haveText('0'))

        get('#one #outer-count').click()
        get('#one #outer-count').should(haveText('1'))
        get('#nested #inner-count').should(haveText('1'))

        // After moving hosts, forwarding still targets the right scopes...
        get('button').click()
        get('#two #outer-count').should(haveText('1'))

        get('#nested #inner-count').click()
        get('#nested #inner-count').should(haveText('2'))
        get('#two #outer-count').should(haveText('1'))
    },
)
