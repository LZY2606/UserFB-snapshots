// Builds Alpine from source and runs the reactive teleport scenarios in a
// jsdom DOM (MutationObserver/CustomEvent included) without any remote
// service or browser socket. Prints ASSERT_OK / ASSERT_FAIL lines and exits
// non-zero on any failure.
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { build } from 'esbuild';
import { JSDOM } from 'jsdom';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const out = path.join(root, 'task_support/e2e/.browser');
fs.mkdirSync(out, { recursive: true });

const built = await build({
    entryPoints: [path.join(root, 'packages/alpinejs/src/index.js')],
    bundle: true,
    format: 'iife',
    globalName: 'SeedAPI',
    platform: 'browser',
    write: false,
    nodePaths: [path.join(root, 'task_support/node_modules')],
    define: {
        'process.env.NODE_ENV': '"development"',
        'import.meta.env.DEV': 'false',
        'import.meta.env.PROD': 'true',
        'ALPINE_VERSION': '"seed"',
        'PACKAGE_VERSION': '"seed"',
    },
});
const bundle = built.outputFiles[0].text;
fs.writeFileSync(path.join(out, 'bundle.js'), bundle);

const dom = new JSDOM('<!doctype html><html><body></body></html>', {
    url: 'http://localhost/',
    pretendToBeVisual: true,
    runScripts: 'outside-only',
});
const { window } = dom;

window.eval(bundle);

const scenario = `(async () => {
const Alpine = SeedAPI.default;
const results = [];
const ok = (name, cond) => results.push((cond ? 'ASSERT_OK ' : 'ASSERT_FAIL ') + name);
const fmt = v => (v && v.nodeType) ? '<' + v.nodeName.toLowerCase() + (v.id ? '#' + v.id : '') + '>' : JSON.stringify(v);
const eq = (name, a, b) => results.push((a === b ? 'ASSERT_OK ' : 'ASSERT_FAIL ') + name + ' (got ' + fmt(a) + ', want ' + fmt(b) + ')');
const same = (name, a, b) => results.push((a === b ? 'ASSERT_OK ' : 'ASSERT_FAIL ') + name + (a === b ? ' (same node)' : ' (different nodes)'));
const tick = (ms = 40) => new Promise(r => setTimeout(r, ms));
const $ = s => document.querySelector(s);
const $$ = s => Array.from(document.querySelectorAll(s));

window.addEventListener('error', e => results.push('ASSERT_FAIL uncaught: ' + e.message));
window.addEventListener('unhandledrejection', e => results.push('ASSERT_FAIL unhandled rejection: ' + e.reason));

document.body.innerHTML = \`
<div x-data="{
        layout: 'wide',
        inits: 0,
        destroys: 0,
        probes: 0,
        nestedClicks: 0,
        outerClicks: 0,
        host() { return this.layout === 'wide' ? '#sidebar' : '#footer' },
    }">

    <button id="go-wide" @click="layout = 'wide'">wide</button>
    <button id="go-narrow" @click="layout = 'narrow'">narrow</button>
    <button id="drop-sidebar" @click="$refs.sidebar.remove()">drop sidebar</button>
    <button id="restore-sidebar" @click="$root.append(Object.assign(document.createElement('aside'), { id: 'sidebar' }))">restore sidebar</button>
    <button id="drop-footer" @click="$refs.footer.remove()">drop footer</button>
    <button id="restore-footer" @click="$root.append(Object.assign(document.createElement('footer'), { id: 'footer' }))">restore footer</button>
    <button id="remove-template" @click="$refs.panelTemplate.remove()">remove template</button>

    <aside id="sidebar" x-ref="sidebar"></aside>
    <footer id="footer" x-ref="footer"></footer>

    <!-- Reactive-target helper panel: same panel, host chosen by an expression -->
    <template x-teleport.target="host()" x-ref="panelTemplate" @panel-click="outerClicks++">
        <section id="panel"
                 x-data="{
                     note: 'local-state',
                     init() { inits++ },
                     destroy() { destroys++ },
                 }">
            <input id="panel-input" x-model="note" type="text">
            <span id="panel-note" x-text="note"></span>
            <span id="panel-layout" x-text="layout"></span>
            <button id="panel-btn" @click="$dispatch('panel-click')">forward</button>

            <!-- Inner component: re-init would bump this counter again -->
            <span id="bind-probe" x-data="{ init() { probes++ } }"></span>

            <!-- Nested teleport: its events must stay in this template scope -->
            <template x-teleport="#nested-host" @nested-click="nestedClicks++">
                <button id="nested-btn" @click="$dispatch('nested-click')">nested</button>
            </template>
        </section>
    </template>
</div>
<div id="nested-host"></div>
\`;

Alpine.start();
await tick();

// --- Static selector (no modifier) still works exactly as before ---
document.body.insertAdjacentHTML('beforeend', \`
<div x-data="{ n: 7, staticDestroys: 0 }" id="static-root">
    <button id="remove-static" @click="$refs.staticTemplate.remove()">remove</button>
    <template x-teleport="#static-target" x-ref="staticTemplate">
        <span id="static-span" x-data="{ destroy() { staticDestroys++ } }" x-text="n"></span>
    </template>
</div>
<div id="static-target"></div>\`);
await tick();
eq('static selector still teleports', $('#static-target #static-span')?.textContent, '7');
$('#remove-static').click();
await tick();
ok('static clone removed with its template', $('#static-span') == null);
eq('static clone destroy hook still fires', Alpine.$data($('#static-root')).staticDestroys, 1);

// --- 1. Initial placement inside the sidebar ---
ok('initial host is sidebar', $('#sidebar #panel') != null);
ok('panel not in footer initially', $('#footer #panel') == null);
ok('nested teleport rendered', $('#nested-host #nested-btn') != null);

const data = Alpine.$data($('#panel'));
eq('x-init ran exactly once', data.inits, 1);
eq('inner component initialised once', data.probes, 1);
const panelNode = $('#panel');

// Type into the panel before moving it.
const input = $('#panel-input');
input.value = 'typed-value';
input.dispatchEvent(new Event('input', { bubbles: true }));
await tick();
eq('input value stored in local x-data', data.note, 'typed-value');
eq('x-model subscription alive before move', $('#panel-note').textContent, 'typed-value');

// --- 2. Switch host: narrow layout moves the existing clone to the footer ---
$('#go-narrow').click();
await tick();
ok('panel moved into footer', $('#footer #panel') != null);
ok('panel removed from sidebar', $('#sidebar #panel') == null);
same('same DOM node was moved', $('#panel'), panelNode);
eq('input value retained across move', $('#panel-input').value, 'typed-value');
eq('local x-data retained across move', data.note, 'typed-value');
eq('no duplicate x-init on move', data.inits, 1);
eq('no duplicate inner init on move', data.probes, 1);
eq('no destroy on move', data.destroys, 0);
eq('reactive text followed scope state', $('#panel-layout').textContent, 'narrow');
data.note = 'second-typing';
await tick();
eq('reactive subscription still updating after move', $('#panel-note').textContent, 'second-typing');

// Nested teleport still functional after the outer move, events stay scoped.
$('#nested-btn').click();
await tick();
eq('nested event reached its own template scope', data.nestedClicks, 1);
$('#panel-btn').click();
await tick();
eq('outer forwarded event reached its template scope', data.outerClicks, 1);

// --- 3. Switch back to the sidebar ---
$('#go-wide').click();
await tick();
ok('panel moved back into sidebar', $('#sidebar #panel') != null);
same('still the same DOM node', $('#panel'), panelNode);
eq('state still retained', $('#panel-input').value, 'second-typing');
eq('still single x-init', data.inits, 1);
eq('still no destroy', data.destroys, 0);

// --- 4. Host is removed from the page entirely: park, do not destroy ---
$('#drop-sidebar').click();
await tick();
ok('panel not left in the document without a host', ! document.body.contains($('#panel')));
eq('panel node itself still alive (parked, detached)', panelNode.isConnected, false);
eq('local state kept while parked', data.note, 'second-typing');
eq('not destroyed while waiting', data.destroys, 0);
eq('not re-initialised while waiting', data.inits, 1);

// Reactive selector flips while the panel is parked.
$('#go-narrow').click();
await tick();
ok('panel reappears in footer once a host exists', $('#footer #panel') != null);
same('same node reattached after parking', $('#panel'), panelNode);
eq('state survived parking', $('#panel-input').value, 'second-typing');
eq('still no duplicate init after reattach', data.inits, 1);

// --- 5. Host removed briefly, selector changes while parked, then it returns ---
$('#drop-footer').click();
await tick();
ok('removing the current host parks the panel', ! document.body.contains($('#panel')));
eq('parked panel keeps state', data.note, 'second-typing');
// Selector changes while both possible hosts are absent from the document.
$('#go-wide').click();
await tick();
ok('panel stays parked while the new selector host is absent too', ! document.body.contains($('#panel')));
// A host reappears, but for the *old* selector: the panel must stay parked.
$('#restore-footer').click();
await tick();
ok('panel not attached to a stale, non-matching host', $('#footer #panel') == null);
// When the host matching the current selector returns, the waiting panel resumes.
$('#restore-sidebar').click();
await tick();
ok('panel returns when its matching host is reinserted', $('#sidebar #panel') != null);
same('same node after empty-host cycle', $('#panel'), panelNode);
eq('no extra init across parking cycles', data.inits, 1);
eq('no extra destroy across parking cycles', data.destroys, 0);
eq('no extra inner component init across parking cycles', data.probes, 1);

// --- 6. Remove the template: panel and its waiting logic are released ---
$('#remove-template').click();
await tick();
ok('panel removed with template', $('#panel') == null);
eq('destroy hook fired exactly once', data.destroys, 1);

// Reactive selector changes and hosts move, but nothing resurrects the panel.
$('#go-narrow').click();
await tick();
ok('panel is not resurrected after template removal', $('#panel') == null);
ok('nested clone removed with its template', $('#nested-btn') == null);

// --- 7. Missing host at startup: parked, then attached when host appears ---
document.body.insertAdjacentHTML('beforeend', \`
<div x-data="{ sel: '#late-host' }" id="late-root">
    <template x-teleport.target="sel">
        <span id="late-panel">late</span>
    </template>
</div>\`);
await tick();
ok('panel parked when host missing at startup', $('#late-panel') == null);
document.body.insertAdjacentHTML('beforeend', '<div id="late-host"></div>');
await tick();
ok('parked panel attaches when host appears later', $('#late-host #late-panel') != null);

// --- 8. Responsive layout driven by matchMedia, no remote service involved ---
let wideMatches = true;
const wideQuery = {
    matches: true,
    listeners: new Set(),
    addEventListener(type, fn) { this.listeners.add(fn); },
    removeEventListener(type, fn) { this.listeners.delete(fn); },
    addListener(fn) { this.listeners.add(fn); },
    removeListener(fn) { this.listeners.delete(fn); },
};
window.matchMedia = query => query.includes('900px') ? wideQuery : { matches: false, listeners: new Set(), addEventListener() {}, removeEventListener() {} };

document.body.insertAdjacentHTML('beforeend', \`
<div x-data="{ layout: window.matchMedia('(min-width: 900px)').matches ? 'wide' : 'narrow' }"
     x-effect="window.matchMedia('(min-width: 900px)').addEventListener('change', e => layout = e.matches ? 'wide' : 'narrow')"
     id="responsive-root">
    <aside id="r-sidebar"></aside>
    <footer id="r-footer"></footer>
    <template x-teleport.target="layout === 'wide' ? '#r-sidebar' : '#r-footer'">
        <p id="r-panel">helper</p>
    </template>
</div>\`);
await tick();
ok('wide viewport puts the helper in the sidebar', $('#r-sidebar #r-panel') != null);

wideQuery.matches = false;
wideQuery.listeners.forEach(fn => fn({ matches: false }));
await tick();
ok('narrow viewport moves the helper to the footer', $('#r-footer #r-panel') != null);
ok('sidebar no longer hosts the helper', $('#r-sidebar #r-panel') == null);

wideQuery.matches = true;
wideQuery.listeners.forEach(fn => fn({ matches: true }));
await tick();
ok('wide viewport moves the helper back to the sidebar', $('#r-sidebar #r-panel') != null);
ok('footer no longer hosts the helper', $('#r-footer #r-panel') == null);

// --- 9. Placement modifiers (.append) keep working with a reactive target ---
document.body.insertAdjacentHTML('beforeend', \`
<div x-data="{ layout: 'wide' }" id="mod-root">
    <button id="mod-narrow" @click="layout = 'narrow'">narrow</button>
    <aside id="m-sidebar">sidebar</aside>
    <footer id="m-footer">footer</footer>
    <template x-teleport.target.append="layout === 'wide' ? '#m-sidebar' : '#m-footer'">
        <span id="m-panel">panel</span>
    </template>
</div>\`);
await tick();
ok('append places the panel right after the sidebar host', $('#m-sidebar').nextElementSibling === $('#m-panel'));
ok('append panel is a sibling, not a child of the host', $('#m-sidebar #m-panel') == null);
$('#mod-narrow').click();
await tick();
ok('append moves the same panel after the footer host', $('#m-footer').nextElementSibling === $('#m-panel'));
ok('panel no longer follows the sidebar', $('#m-sidebar').nextElementSibling !== $('#m-panel'));

// --- 10. An x-if wrapping a .target teleport still destroys the clone on removal ---
document.body.insertAdjacentHTML('beforeend', \`
<div x-data="{ show: true, shown: 'original', ifDestroys: 0 }" id="if-root">
    <button id="toggle-if" @click="show = false">hide</button>
    <template x-if="show">
        <div>
            <template x-teleport.target="'#if-host'">
                <button id="if-panel" x-data="{ destroy() { ifDestroys++ } }">panel</button>
            </template>
        </div>
    </template>
</div>
<div id="if-host"></div>\`);
await tick();
ok('teleport inside x-if rendered', $('#if-host #if-panel') != null);
$('#toggle-if').click();
await tick();
ok('x-if removal destroys the teleported clone', $('#if-panel') == null);
eq('destroy hook fired when x-if collapsed', Alpine.$data($('#if-root')).ifDestroys, 1);

// --- 11. Morph-style cloneNode of a .target teleport must not throw or place nodes ---
document.body.insertAdjacentHTML('beforeend', \`
<div id="morph-root" x-data="{ n: 1 }">
    <template id="morph-template" x-teleport.target="'#morph-host'">
        <span id="morph-panel" x-text="n"></span>
    </template>
</div>
<div id="morph-host"></div>\`);
await tick();
ok('live morph teleport rendered', $('#morph-host #morph-panel') != null);
let probe;
try {
    probe = $('#morph-template').cloneNode(true);
    Alpine.cloneNode($('#morph-template'), probe);
    ok('cloneNode of a .target teleport succeeds', true);
} catch (e) {
    ok('cloneNode of a .target teleport succeeds: ' + e.message, false);
}
ok('clone did not place a second live panel', $$('#morph-host #morph-panel').length === 1);

return results;
})()`;

const results = await window.eval(scenario);
console.log(results.join('\n'));

const failed = results.filter(r => r.startsWith('ASSERT_FAIL'));
if (failed.length) {
    console.error('HARNESS_FAIL ' + failed.length + ' failure(s)');
    process.exitCode = 1;
} else {
    console.log('HARNESS_OK all ' + results.length + ' assertions passed');
}
