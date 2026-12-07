import { exist, haveText, html, notExist, test, haveData, haveProperty } from '../../utils'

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

test('x-teleport.reactive moves the existing clone when the target changes',
    [html`
        <div x-data="{ wide: true, count: 1, inits: 0 }" id="a">
            <button id="toggle" @click="wide = ! wide">Toggle</button>
            <button id="inc" @click="count++">Inc</button>

            <template x-teleport.reactive="wide ? '#sidebar' : '#footer'">
                <div x-data="{ local: 'kept' }" x-init="inits++">
                    <input x-model="local">
                    <span x-text="count"></span>
                    <em x-text="local"></em>
                </div>
            </template>
        </div>

        <section id="sidebar"></section>
        <footer id="footer"></footer>
    `],
    ({ get }) => {
        get('#sidebar div').should(exist())
        get('#footer div').should(notExist())
        get('#a').should(haveData('inits', 1))

        // Local state and subscriptions work before moving...
        get('#sidebar input').type('hello')
        get('#sidebar em').should(haveText('hello'))
        get('#inc').click()
        get('#sidebar span').should(haveText('2'))

        // Switch hosts: the same clone is moved, not recreated...
        get('#toggle').click()
        get('#sidebar div').should(notExist())
        get('#footer div').should(exist())
        get('#footer input').should(haveProperty('value', 'hello'))
        get('#footer em').should(haveText('hello'))
        get('#footer span').should(haveText('2'))
        get('#a').should(haveData('inits', 1))

        // Subscriptions and local x-data still work after moving...
        get('#inc').click()
        get('#footer span').should(haveText('3'))
        get('#footer input').clear().type('world')
        get('#footer em').should(haveText('world'))

        // And moving back is just as seamless...
        get('#toggle').click()
        get('#sidebar div').should(exist())
        get('#sidebar input').should(haveProperty('value', 'world'))
        get('#sidebar span').should(haveText('3'))
        get('#a').should(haveData('inits', 1))
    },
)

test('x-teleport.reactive waits for a target that appears later',
    [html`
        <div x-data="{ show: false }">
            <button @click="show = true">Show host</button>

            <template x-teleport.reactive="'#host'">
                <h1>Panel</h1>
            </template>

            <template x-if="show">
                <section id="host"></section>
            </template>
        </div>
    `],
    ({ get }) => {
        get('h1').should(notExist())
        get('button').click()
        get('#host h1').should(exist())
    },
)

test('x-teleport.reactive parks the panel when the target is removed and restores it when re-inserted',
    [html`
        <div x-data="{ show: true, count: 1, inits: 0, destroys: 0 }" id="a">
            <button id="toggle-host" @click="show = ! show">Toggle host</button>
            <button id="inc" @click="count++">Inc</button>

            <template x-teleport.reactive="'#host'">
                <div x-data="{
                    local: 'kept',
                    init() { inits++ },
                    destroy() { destroys++ },
                }">
                    <input x-model="local">
                    <span x-text="count"></span>
                </div>
            </template>

            <template x-if="show">
                <section id="host"></section>
            </template>
        </div>
    `],
    ({ get }) => {
        get('#host div').should(exist())
        get('#host input').type('hello')
        get('#a').should(haveData('inits', 1))

        // Remove the host from the page: the panel is parked, not destroyed...
        get('#toggle-host').click()
        get('#host').should(notExist())
        get('div[data-teleport-target]').should(notExist())
        get('#a').should(haveData('destroys', 0))

        // Re-insert the host: the same panel comes back with its state...
        get('#toggle-host').click()
        get('#host div').should(exist())
        get('#host input').should(haveProperty('value', 'hello'))
        get('#a').should(haveData('inits', 1))
        get('#a').should(haveData('destroys', 0))

        get('#inc').click()
        get('#host span').should(haveText('2'))
    },
)

test('x-teleport.reactive survives the target being removed and re-inserted with plain DOM APIs',
    [html`
        <div x-data="{ count: 1, destroys: 0 }" id="a">
            <button id="remove-host" @click="window._host = document.querySelector('#host'); window._host.remove()">Remove host</button>
            <button id="add-host" @click="document.body.appendChild(window._host)">Add host</button>
            <button id="inc" @click="count++">Inc</button>

            <template x-teleport.reactive="'#host'">
                <div x-data="{ destroy() { destroys++ } }">
                    <span x-text="count"></span>
                </div>
            </template>
        </div>

        <section id="host"></section>
    `],
    ({ get }) => {
        get('#host div').should(exist())

        get('#remove-host').click()
        get('div[data-teleport-target]').should(notExist())
        get('#a').should(haveData('destroys', 0))

        get('#add-host').click()
        get('#host div').should(exist())
        get('#a').should(haveData('destroys', 0))

        get('#inc').click()
        get('#host span').should(haveText('2'))
    },
)

test('removing the source template releases a reactive teleport and its waiting logic',
    [html`
        <div x-data="{ showTemplate: true, showHost: false, destroys: 0 }" id="a">
            <button id="remove-template" @click="showTemplate = false">Remove template</button>
            <button id="add-host" @click="showHost = true">Add host</button>

            <template x-if="showTemplate">
                <div>
                    <template x-teleport.reactive="'#host'">
                        <h1 x-data="{ destroy() { destroys++ } }">Panel</h1>
                    </template>
                </div>
            </template>

            <template x-if="showHost">
                <section id="host"></section>
            </template>
        </div>
    `],
    ({ get }) => {
        // The panel is parked, waiting for a host...
        get('h1').should(notExist())

        // Removing the template destroys the parked panel...
        get('#remove-template').click()
        get('#a').should(haveData('destroys', 1))

        // ...and a host appearing later does not resurrect it:
        get('#add-host').click()
        get('#host').should(exist())
        get('h1').should(notExist())
    },
)

test('removing the source template removes a reactively teleported panel',
    [html`
        <div x-data="{ show: true }">
            <button @click="show = false">Remove</button>

            <template x-if="show">
                <div>
                    <template x-teleport.reactive="'#host'">
                        <h1>Panel</h1>
                    </template>
                </div>
            </template>
        </div>

        <section id="host"></section>
    `],
    ({ get }) => {
        get('#host h1').should(exist())
        get('button').click()
        get('#host h1').should(notExist())
    },
)

test('nested teleports keep forwarding events to their template scope after a reactive move',
    [html`
        <div x-data="{ wide: true, count: 0 }" id="a">
            <button id="toggle" @click="wide = ! wide">Toggle</button>

            <template x-teleport.reactive="wide ? '#sidebar' : '#footer'">
                <div>
                    <span x-text="count"></span>

                    <template x-teleport="#modals" @click="count++">
                        <button id="nested">Nested</button>
                    </template>
                </div>
            </template>
        </div>

        <section id="sidebar"></section>
        <footer id="footer"></footer>
        <div id="modals"></div>
    `],
    ({ get }) => {
        get('#sidebar span').should(haveText('0'))
        get('#modals #nested').should(exist())

        // Events from the nested teleport reach the template scope...
        get('#nested').click()
        get('#sidebar span').should(haveText('1'))

        // Move the outer panel: the nested teleport keeps working...
        get('#toggle').click()
        get('#sidebar span').should(notExist())
        get('#footer span').should(haveText('1'))
        get('#nested').click()
        get('#footer span').should(haveText('2'))
    },
)
