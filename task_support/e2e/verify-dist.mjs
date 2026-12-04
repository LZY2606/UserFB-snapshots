// Validates the actual built artifact packages/alpinejs/dist/cdn.js (the same
// bundle the Cypress spec page loads) against the reactive teleport behavior.
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { JSDOM } from 'jsdom';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const cdn = fs.readFileSync(path.join(root, 'packages/alpinejs/dist/cdn.js'), 'utf8');

const dom = new JSDOM('<!doctype html><html><body></body></html>', {
    url: 'http://localhost/', pretendToBeVisual: true, runScripts: 'outside-only',
});
const { window } = dom;
window.eval(cdn);

const scenario = `(async () => {
const tick = (ms = 30) => new Promise(r => setTimeout(r, ms));
const $ = s => document.querySelector(s);
const out = [];
await tick(); // let the CDN build auto-start

document.body.innerHTML = \`
<div x-data="{ layout: 'wide', inits: 0, destroys: 0 }">
    <button id="n" @click="layout = 'narrow'">n</button>
    <button id="w" @click="layout = 'wide'">w</button>
    <button id="drop" @click="$refs.s.remove()">drop</button>
    <button id="restore" @click="$root.append(Object.assign(document.createElement('aside'), { id: 's' }))">restore</button>
    <button id="kill" @click="$refs.t.remove()">kill</button>
    <aside id="s" x-ref="s"></aside>
    <footer id="f"></footer>
    <template x-teleport.target="layout === 'wide' ? '#s' : '#f'" x-ref="t">
        <section id="p" x-data="{ note: 'x', init(){ inits++ }, destroy(){ destroys++ } }">
            <input id="i" x-model="note">
        </section>
    </template>
</div>\`;
await tick();
out.push(['initial in sidebar', !! $('#s #p')]);
const node = $('#p');
$('#i').value = 'kept'; $('#i').dispatchEvent(new Event('input', { bubbles: true }));
await tick();
$('#n').click(); await tick();
out.push(['moved to footer', !! $('#f #p')]);
out.push(['same node', $('#p') === node]);
out.push(['value kept', $('#i').value === 'kept']);
out.push(['init once', window.Alpine.$data($('#p')).inits === 1]);
// Move back to the sidebar, then remove the host currently holding the panel.
$('#w').click(); await tick();
out.push(['back in sidebar', !! $('#s #p')]);
$('#drop').click(); await tick();
out.push(['parked when host removed', ! document.body.contains($('#p')) && node.isConnected === false]);
out.push(['not destroyed while parked', window.Alpine.$data(node).destroys === 0]);
$('#restore').click(); await tick();
out.push(['reattached to restored host', !! $('#s #p') && $('#p') === node]);
$('#kill').click(); await tick();
out.push(['destroyed with template', window.Alpine.$data(node).destroys === 1 && $('#p') === null]);
const failed = out.filter(([, ok]) => !ok);
out.forEach(([name, ok]) => console.log((ok ? 'DIST_OK ' : 'DIST_FAIL ') + name));
console.log(failed.length ? 'DIST_HARNESS_FAIL' : 'DIST_HARNESS_OK');
return failed.length;
})()`;

const failures = await window.eval(scenario);
process.exitCode = failures ? 1 : 0;
