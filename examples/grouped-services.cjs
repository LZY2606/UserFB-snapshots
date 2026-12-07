'use strict';

// examples/grouped-services.cjs
//
// Two Architect groups ("west" and "east") reuse the SAME in-memory store
// package and the SAME local service names ("store" / "reader").  Each group
// runs its own setup() and keeps a private data table; only the explicitly
// exported ports (westStore/westReader, eastStore/eastReader) are visible at
// the root.  The example writes different records through the two public
// store ports and prints the independent snapshots read by each group's
// consumer extension, together with the root public service names.
//
// Run with no dependencies installed:
//     node examples/grouped-services.cjs

const path = require('path');
const ar = require('../architect');

const BASE = path.resolve(__dirname, '..');
const STORE = './tests/fixtures/plugins/mem-store';
const READER = './tests/fixtures/plugins/mem-reader';

function call(fn) {
    const args = Array.prototype.slice.call(arguments, 1);
    return new Promise(function (resolve, reject) {
        args.push(function (err, value) {
            if (err) return reject(err);
            resolve(value);
        });
        fn.apply(null, args);
    });
}

const config = ar.resolveConfig([
    {
        group: 'west',
        // Inside the group the plugin still sees the local name "store".
        // exports maps the root-visible name -> the group's inner name.
        exports: { westStore: 'store', westReader: 'reader' },
        plugins: [
            {
                packagePath: STORE,
                id: 'west-memory',
                initial: {
                    team: { name: 'West Team', score: 10 }
                }
            },
            { packagePath: READER }
        ]
    },
    {
        group: 'east',
        exports: { eastStore: 'store', eastReader: 'reader' },
        plugins: [
            {
                packagePath: STORE,
                id: 'east-memory',
                initial: {
                    team: { name: 'East Team', score: 7 }
                }
            },
            { packagePath: READER }
        ]
    }
], BASE);

ar.createApp(config, function (err, app) {
    if (err) {
        console.error('Failed to start grouped app:', err);
        process.exitCode = 1;
        return;
    }

    run(app).then(function () {
        app.destroy();
        console.log('\nEXAMPLE_OK: two isolated grouped extensions ran from one shared module.');
    }).catch(function (error) {
        console.error('Example failed:', error);
        app.destroy();
        process.exitCode = 1;
    });
});

async function run(app) {
    const publicNames = Object.keys(app.services).filter(function (name) {
        return name !== 'hub';
    }).sort();

    console.log('Root public service names:', publicNames.join(', '));
    console.log('Private local names "store"/"reader" are NOT on app.services:',
        app.services.store === undefined && app.services.reader === undefined);
    console.log('');

    const westStore = app.getService('westStore');
    const eastStore = app.getService('eastStore');
    const westReader = app.getService('westReader');
    const eastReader = app.getService('eastReader');

    // Write different records into each group's private store via its port.
    await call(westStore.put, 'order-1001', { id: 'order-1001', side: 'west', item: 'widget', qty: 3 });
    await call(westStore.put, 'order-1002', { id: 'order-1002', side: 'west', item: 'gadget', qty: 1 });
    await call(eastStore.put, 'order-2001', { id: 'order-2001', side: 'east', item: 'widget', qty: 9 });

    // Each group's own consumer extension snapshots only its own store.
    const westSnapshot = await call(westReader.snapshot);
    const eastSnapshot = await call(eastReader.snapshot);

    console.log('--- west group reader (scopePath ["west"]) ---');
    console.log(JSON.stringify(westSnapshot, null, 2));
    console.log('');
    console.log('--- east group reader (scopePath ["east"]) ---');
    console.log(JSON.stringify(eastSnapshot, null, 2));
    console.log('');

    console.log('Alias/provider bookkeeping (pluginToPackage):');
    ['westStore', 'westReader', 'eastStore', 'eastReader'].forEach(function (name) {
        const meta = app.pluginToPackage[name];
        console.log('  ' + name + ' -> ' + meta.package +
            '  scopePath=' + JSON.stringify(meta.scopePath) +
            '  path=' + meta.path);
    });
    console.log('');
    console.log('packages (public aliases only):', JSON.stringify(app.packages));

    // Hard isolation checks for the demo's own guarantees.
    const westKeys = Object.keys(westSnapshot).sort();
    const eastKeys = Object.keys(eastSnapshot).sort();
    if (westKeys.some(function (k) { return k.indexOf('order-2') === 0 || k === 'team' && westSnapshot.team.name !== 'West Team'; })) {
        throw new Error('west snapshot leaked east data: ' + JSON.stringify(westSnapshot));
    }
    if (eastKeys.some(function (k) { return k.indexOf('order-1') === 0; })) {
        throw new Error('east snapshot leaked west records: ' + JSON.stringify(eastSnapshot));
    }
    if (westStore === eastStore) {
        throw new Error('the two groups must receive distinct store objects');
    }
}
