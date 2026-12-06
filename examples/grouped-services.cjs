'use strict';
// Runnable example: one server application installs two independent extension
// groups.  Both groups reuse the same on-disk storage package
// (demos/calculator/plugins/db) and the same local service names ("database",
// "ledger"); only the selected ports are exported to the root application.
//
// Run from the repository root:  node examples/grouped-services.cjs
// No npm install is required - only Node standard modules and local code.
const path = require('node:path');
const architect = require('../architect');

const STORAGE_PACKAGE = './demos/calculator/plugins/db';
const REPO_ROOT = path.resolve(__dirname, '..');

// A small extension that consumes the group-local "database" service and
// presents a "ledger" facade.  It knows nothing about group names or ports.
function ledgerExtension() {
    return {
        packagePath: 'extensions/in-memory-ledger',
        provides: ['ledger'],
        consumes: ['database'],
        setup: function setup(options, imports, register) {
            const database = imports.database;
            let sequence = 0;

            function listEntries(callback) {
                database.keys(function (keys) {
                    // Only surface records this ledger created; the storage
                    // package may already hold unrelated default entries.
                    const ledgerKeys = keys.filter(function (key) {
                        return key.indexOf('rec-') === 0;
                    });
                    const entries = [];
                    let remaining = ledgerKeys.length;
                    if (!remaining) return callback(entries);
                    ledgerKeys.forEach(function (key) {
                        database.get(key, function (entry) {
                            entries.push(entry);
                            if (!--remaining) {
                                entries.sort(function (a, b) { return a.id < b.id ? -1 : 1; });
                                callback(entries);
                            }
                        });
                    });
                });
            }

            register(null, {
                ledger: {
                    scopePath: options.scopePath.slice(),
                    record: function (entry, callback) {
                        const id = 'rec-' + (++sequence);
                        database.put(id, Object.assign({ id: id }, entry), function () {
                            callback(id);
                        });
                    },
                    list: listEntries
                }
            });
        }
    };
}

function groupConfig(name) {
    // Both groups share identical internal service names ("database" and
    // "ledger"); the distinct root port names are assigned by the caller.
    return {
        group: name,
        exports: {},
        plugins: [
            { packagePath: STORAGE_PACKAGE },
            ledgerExtension()
        ]
    };
}

function startApp(config) {
    return new Promise(function (resolve, reject) {
        architect.createApp(config, function (err, app) {
            if (err) return reject(err);
            resolve(app);
        });
    });
}

// The storage package uses value-style callbacks (cb(value), cb()); wrap each
// shape explicitly rather than assuming a node-style (err, value) signature.
function record(ledger, entry) {
    return new Promise(function (resolve) { ledger.record(entry, resolve); });
}
function list(ledger) {
    return new Promise(function (resolve) { ledger.list(resolve); });
}
function get(store, key) {
    return new Promise(function (resolve) { store.get(key, resolve); });
}

(async function main() {
    const warehouse = groupConfig('warehouse');
    warehouse.exports = { warehouseStore: 'database', warehouseLedger: 'ledger' };

    const shopfront = groupConfig('shopfront');
    shopfront.exports = { shopStore: 'database', shopLedger: 'ledger' };

    const resolved = architect.resolveConfig([warehouse, shopfront], REPO_ROOT);
    const app = await startApp(resolved);

    // Different records flow into each group's private storage instance.
    const warehouseLedger = app.getService('warehouseLedger');
    const shopLedger = app.getService('shopLedger');

    await record(warehouseLedger, { kind: 'pallet', item: 'bolts', qty: 400 });
    await record(warehouseLedger, { kind: 'pallet', item: 'nuts', qty: 320 });
    await record(shopLedger, { kind: 'cart', item: 'bolt-pack', qty: 3 });
    await record(shopLedger, { kind: 'cart', item: 'nut-pack', qty: 5 });

    const warehouseEntries = await list(warehouseLedger);
    const shopEntries = await list(shopLedger);

    console.log('warehouse group (scope %j) records:',
        warehouseLedger.scopePath, warehouseEntries);
    console.log('shopfront group (scope %j) records:',
        shopLedger.scopePath, shopEntries);

    // The two stores are independent instances of one package.  Write a
    // deliberately shared key through each group's raw store and prove the
    // second group cannot read the first group's value.
    const warehouseStore = app.getService('warehouseStore');
    const shopStore = app.getService('shopStore');
    await new Promise(function (done) { warehouseStore.put('shared-key', { owner: 'warehouse' }, done); });
    const shopSharedBefore = await get(shopStore, 'shared-key');
    await new Promise(function (done) { shopStore.put('shared-key', { owner: 'shopfront' }, done); });
    const warehouseSharedAfter = await get(warehouseStore, 'shared-key');
    const shopSharedAfter = await get(shopStore, 'shared-key');
    console.log('cross-group isolation on the same key "shared-key":');
    console.log('  shopfront before its own write =', shopSharedBefore);
    console.log('  warehouse keeps its own value  =', warehouseSharedAfter);
    console.log('  shopfront keeps its own value  =', shopSharedAfter);

    const publicNames = Object.keys(app.pluginToPackage).sort();
    console.log('public service names visible to the root application:', publicNames.join(', '));
    console.log('private names leaked to root?',
        ['database', 'ledger'].some(name => app.services[name] !== undefined));
    console.log('provider scope paths:',
        publicNames.map(name => name + ' -> ' + app.pluginToPackage[name].scopePath.join('/')).join(', '));

    app.destroy();
})().catch(function (err) {
    console.error('grouped-services example failed:', err);
    process.exitCode = 1;
});
