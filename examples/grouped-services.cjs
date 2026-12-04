'use strict';

// Grouped-services example.
//
// Two server-side extension sets share the same physical plugin module and the
// same local service name ("database"), but each group keeps its own instance.
// Only the services selected by each group are exported, under distinct public
// names.
//
// Run with: node examples/grouped-services.cjs

const architect = require('../architect');

// A memory store plugin.  It always provides the local name "database"; the
// group decides which public name (if any) that becomes.
function memoryStore() {
    return {
        packagePath: 'examples/memory-store',
        provides: ['database'],
        consumes: [],
        setup: function (options, imports, register) {
            const records = {};
            register(null, {
                database: {
                    put: function (key, value, callback) {
                        records[key] = value;
                        callback();
                    },
                    get: function (key, callback) {
                        callback(records[key]);
                    },
                    keys: function (callback) {
                        callback(Object.keys(records));
                    }
                }
            });
        }
    };
}

// A consumer that projects a stored record.  Same module and same local names
// in both groups; it distinguishes itself only by options.scopePath.
function invoiceTotal(label) {
    return {
        packagePath: 'examples/invoice-total',
        provides: ['invoiceTotal'],
        consumes: ['database'],
        setup: function (options, imports, register) {
            const database = imports.database;
            register(null, {
                invoiceTotal: {
                    label: label,
                    scope: options.scopePath.join('/'),
                    forKey: function (key, callback) {
                        database.get(key, function (record) {
                            callback(record && record.amount);
                        });
                    }
                }
            });
        }
    };
}

const config = [
    {
        group: 'west',
        imports: {},
        exports: { westDatabase: 'database', westInvoiceTotal: 'invoiceTotal' },
        plugins: [memoryStore(), invoiceTotal('west')]
    },
    {
        group: 'east',
        imports: {},
        exports: { eastDatabase: 'database', eastInvoiceTotal: 'invoiceTotal' },
        plugins: [memoryStore(), invoiceTotal('east')]
    }
];

architect.resolveConfig(config, __dirname);

const app = architect.createApp(config, function (err) {
    if (err) {
        console.error(err && err.message);
        process.exitCode = 1;
        return;
    }

    // Write a different record into each independently instantiated store.
    app.services.westDatabase.put('invoice', { amount: 125 }, function () {});
    app.services.eastDatabase.put('invoice', { amount: 900 }, function () {});

    app.services.westInvoiceTotal.forKey('invoice', function (westTotal) {
        app.services.eastInvoiceTotal.forKey('invoice', function (eastTotal) {
            console.log('public services:', Object.keys(app.services).join(', '));
            console.log('west group (scope ' + app.services.westInvoiceTotal.scope +
                ') invoice: ' + westTotal);
            console.log('east group (scope ' + app.services.eastInvoiceTotal.scope +
                ') invoice: ' + eastTotal);
            console.log('west store keys:', keysOf(app.services.westDatabase));
            console.log('east store keys:', keysOf(app.services.eastDatabase));
            console.log('west and east stores are distinct:',
                app.services.westDatabase !== app.services.eastDatabase);
            app.destroy();
        });
    });
});

app.on('error', function (err) {
    console.error(err && err.message);
    process.exitCode = 1;
});

function keysOf(store) {
    let keys = [];
    store.keys(function (value) { keys = value; });
    return keys.join(',');
}
