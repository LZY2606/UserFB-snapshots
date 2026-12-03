'use strict';

// Demonstrates grouped Architect configs: two memory-storage extensions,
// each in its own group with the same module and the same local service name,
// exporting only the chosen public port to the root.  The two stores must
// stay independent even though they are the same package.
//
// Run with: node examples/grouped-services.cjs

const architect = require('../architect');

// A small in-memory store plugin, used twice.  It only knows its local
// service name, "store", and learns its scope from options.scopePath.
function memoryStore(options, imports, register) {
    const records = {};
    const scope = options.scopePath.join('/') || 'root';
    register(null, {
        store: {
            put: function (key, value) {
                records[key] = value;
            },
            get: function (key) {
                return records[key];
            },
            keys: function () {
                return Object.keys(records);
            },
            scope: scope
        }
    });
}

// An extension that consumes its group's store and records an audit trail.
function auditTrail(options, imports, register) {
    const trail = [];
    register(null, {
        audit: {
            record: function (event) {
                trail.push(event);
                imports.store.put(event.key, event.value);
                return imports.store.put;
            },
            trail: function () {
                return trail.slice();
            }
        }
    });
}

const config = [
    {
        group: 'west',
        imports: {},
        exports: { westStore: 'store', westAudit: 'audit' },
        plugins: [
            { packagePath: 'memory-store', provides: ['store'], consumes: [], setup: memoryStore },
            { packagePath: 'west-audit', provides: ['audit'], consumes: ['store'], setup: auditTrail }
        ]
    },
    {
        group: 'east',
        imports: {},
        exports: { eastStore: 'store', eastAudit: 'audit' },
        plugins: [
            { packagePath: 'memory-store', provides: ['store'], consumes: [], setup: memoryStore },
            { packagePath: 'east-audit', provides: ['audit'], consumes: ['store'], setup: auditTrail }
        ]
    }
];

architect.createApp(config, function (err, app) {
    if (err) {
        console.error('Failed to start:', err.message);
        process.exitCode = 1;
        return;
    }

    const westStore = app.getService('westStore');
    const eastStore = app.getService('eastStore');
    const westAudit = app.getService('westAudit');
    const eastAudit = app.getService('eastAudit');

    console.log('Public services:', Object.keys(app.services).join(', '));

    // Write different records through each group's own audit extension.
    westAudit.record({ key: 'invoice', value: { owner: 'west', total: 10 } });
    eastAudit.record({ key: 'invoice', value: { owner: 'east', total: 20 } });
    westStore.put('memo', 'west memo');
    eastStore.put('memo', 'east memo');

    console.log('\nwest store keys:', westStore.keys().join(', '));
    console.log('west invoice:', JSON.stringify(westStore.get('invoice')));
    console.log('west memo:', westStore.get('memo'));

    console.log('\neast store keys:', eastStore.keys().join(', '));
    console.log('east invoice:', JSON.stringify(eastStore.get('invoice')));
    console.log('east memo:', eastStore.get('memo'));

    console.log('\nwest audit trail:', westAudit.trail().length, 'event(s)');
    console.log('east audit trail:', eastAudit.trail().length, 'event(s)');

    console.log('\nindependent?',
        JSON.stringify(westStore.get('invoice')) !== JSON.stringify(eastStore.get('invoice')),
        '| same object?', westStore === eastStore,
        '| scopes:', westStore.scope + ', ' + eastStore.scope);

    console.log('private "store" name hidden?',
        !Object.prototype.hasOwnProperty.call(app.services, 'store'));

    app.destroy();
});
