'use strict';

// Regression suite for grouped service composition in Architect.
//
// Every test drives the real resolveConfig / createApp / loadAdditionalPlugins
// entry points.  `run(check)` is async; the harness counts check() calls and
// refuses to report success on an empty run.

const architect = require('../architect');
const assert = require('node:assert/strict');
const path = require('node:path');

const ROOT = process.cwd();
const DB_PACKAGE = './demos/calculator/plugins/db';

function resolveAsync(config, base) {
    return new Promise(function (resolve, reject) {
        architect.resolveConfig(config, base || ROOT, function (err, resolved) {
            if (err) return reject(err);
            resolve(resolved);
        });
    });
}

function resolveSync(config, base) {
    return architect.resolveConfig(config, base || ROOT);
}

function create(config) {
    return new Promise(function (resolve, reject) {
        let app;
        try {
            app = architect.createApp(config, function (err, created) {
                if (err) return reject(err);
                resolve(created || app);
            });
        } catch (e) {
            return reject(e);
        }
    });
}

function loadAdditional(app, config) {
    return new Promise(function (resolve, reject) {
        app.loadAdditionalPlugins(config, function (err, sameApp) {
            if (err) return reject(err);
            resolve(sameApp || app);
        });
    });
}

function rejects(promise) {
    return promise.then(function (value) {
        throw new Error('expected rejection, got ' + JSON.stringify(value));
    }, function (err) {
        return err;
    });
}

function leaf(name, provides, consumes, build) {
    return {
        packagePath: 'plugins/' + name,
        provides: provides,
        consumes: consumes,
        setup: function (options, imports, register) {
            register(null, build(imports, options));
        }
    };
}

async function run(check) {
    // ------------------------------------------------------------------
    // 1. The same physical plugin module, installed twice in two groups,
    //    keeps independent state and exposes only chosen public names.
    // ------------------------------------------------------------------
    {
        const config = [
            { group: 'west', imports: {}, exports: { westCache: 'database' }, plugins: [{ packagePath: DB_PACKAGE }] },
            { group: 'east', imports: {}, exports: { eastCache: 'database' }, plugins: [{ packagePath: DB_PACKAGE }] }
        ];
        const resolvedSync = resolveSync(config);
        const resolvedAsync = await resolveAsync(config);
        check(resolvedSync[0].plugins[0].setup === resolvedAsync[0].plugins[0].setup,
            'sync and async resolution load the same plugin module');
        check(resolvedSync[0].plugins[0].packagePath === resolvedSync[1].plugins[0].packagePath,
            'both groups resolve the same package path');

        const scopePaths = [];
        const originalSetup = resolvedSync[0].plugins[0].setup;
        config[0].plugins[0].setup = function (options, imports, register) {
            scopePaths.push(options.scopePath.slice());
            originalSetup(options, imports, register);
        };
        config[1].plugins[0].setup = function (options, imports, register) {
            scopePaths.push(options.scopePath.slice());
            originalSetup(options, imports, register);
        };

        const app = await create(config);
        check(JSON.stringify(scopePaths[0]) === '["west"]',
            'first leaf options scopePath is ["west"]');
        check(JSON.stringify(scopePaths[1]) === '["east"]',
            'second leaf options scopePath is ["east"]');
        check(scopePaths[0] !== scopePaths[1],
            'instances do not share a scopePath array');

        check(typeof app.services.westCache.put === 'function' && typeof app.services.eastCache.put === 'function',
            'both public aliases are present');
        app.services.westCache.put('shared', { total: 1 }, function () {});
        app.services.eastCache.put('shared', { total: 2 }, function () {});
        const west = await new Promise(function (ok) { app.services.westCache.get('shared', ok); });
        const east = await new Promise(function (ok) { app.services.eastCache.get('shared', ok); });
        check(west.total === 1 && east.total === 2,
            'the two instances hold independent records');
        check(Object.keys(app.services).indexOf('database') === -1,
            'local service name is private to the group');
        check(app.pluginToPackage.westCache.scopePath.join(',') === 'west',
            'pluginToPackage alias records its scopePath');
        check(app.getService('westCache') === app.services.westCache,
            'getService sees the same public service object');
        app.destroy();
    }

    // ------------------------------------------------------------------
    // 2. One private service exported through nested groups under two names
    //    stays the same object and setup runs exactly once.
    // ------------------------------------------------------------------
    {
        let setups = 0;
        const store = { records: [] };
        const leafPlugin = {
            packagePath: 'plugins/nested',
            provides: ['cache'],
            consumes: [],
            setup: function (options, imports, register) {
                setups++;
                check(JSON.stringify(options.scopePath) === '["outer","inner"]',
                    'nested leaf scopePath is root-to-leaf');
                register(null, { cache: store });
            }
        };
        const config = [{
            group: 'outer',
            imports: {},
            exports: { outerA: 'a', outerB: 'b' },
            plugins: [{
                group: 'inner',
                imports: {},
                exports: { a: 'cache', b: 'cache' },
                plugins: [leafPlugin]
            }]
        }];
        const app = await create(config);
        check(setups === 1, 'one provider setup despite two exported names');
        check(app.services.outerA === store && app.services.outerB === store,
            'both aliases reference the same object');
        check(app.getService('outerA') === app.getService('outerB'),
            'getService returns the shared object for both aliases');
        check(app.pluginToPackage.outerA.path === app.pluginToPackage.outerB.path,
            'public aliases point at the actual provider path');
        app.destroy();
    }

    // ------------------------------------------------------------------
    // 3. Group-level apparent cycle: left exports leftSeed, right imports it
    //    through leftInput and exports rightOut; finish consumes rightOut.
    //    Real leaf dependencies dictate seed -> grow -> finish.
    // ------------------------------------------------------------------
    {
        const order = [];
        const seed = leaf('seed', ['leftSeed'], [], function () {
            return { leftSeed: { value: 1 } };
        });
        seed.setup = function (options, imports, register) {
            order.push('seed');
            process.nextTick(function () {
                register(null, { leftSeed: { value: 1 } });
            });
        };
        const grow = leaf('grow', ['rightOut'], ['leftInput'], function (imports) {
            return { rightOut: { value: imports.leftInput.value + 1 } };
        });
        grow.setup = function (options, imports, register) {
            order.push('grow');
            check(imports.leftInput.value === 1, 'grow sees leftSeed through the port');
            process.nextTick(function () {
                register(null, { rightOut: { value: imports.leftInput.value + 1 } });
            });
        };
        const finish = leaf('finish', ['leftDone'], ['rightInput'], function (imports) {
            return { leftDone: { value: imports.rightInput.value + 1 } };
        });
        finish.setup = function (options, imports, register) {
            order.push('finish');
            check(imports.rightInput.value === 2, 'finish sees rightOut through the import');
            process.nextTick(function () {
                register(null, { leftDone: { value: imports.rightInput.value + 1 } });
            });
        };

        const config = [
            {
                group: 'left',
                imports: { rightInput: 'rightOut' },
                exports: { leftSeed: 'leftSeed', leftDone: 'leftDone' },
                plugins: [seed, finish]
            },
            {
                group: 'right',
                imports: { leftInput: 'leftSeed' },
                exports: { rightOut: 'rightOut' },
                plugins: [grow]
            }
        ];
        const app = await create(config);
        check(order.join(',') === 'seed,grow,finish',
            'real leaf order is seed,grow,finish');
        check(app.services.leftSeed && app.services.leftSeed.value === 1,
            'leftSeed is exported');
        check(app.services.rightOut && app.services.rightOut.value === 2,
            'rightOut is exported');
        check(app.services.leftDone && app.services.leftDone.value === 3,
            'leftDone is exported after finish registers');
        check(Object.keys(app.pluginToPackage).indexOf('leftInput') === -1,
            'import aliases are not leaked as public services');
        app.destroy();
    }

    // ------------------------------------------------------------------
    // 4. A pure port ring (imports/exports forwarding with no provider)
    //    is rejected before any setup.
    // ------------------------------------------------------------------
    {
        let setups = 0;
        const config = [
            { group: 'a', imports: { forwarded: 'bPort' }, exports: { aPort: 'forwarded' }, plugins: [] },
            { group: 'b', imports: { forwarded: 'aPort' }, exports: { bPort: 'forwarded' }, plugins: [] }
        ];
        // Leave a leaf in a unrelated group to make sure nothing ran either.
        config.push({ group: 'c', exports: {}, plugins: [{
            packagePath: 'plugins/c', provides: ['c'], consumes: [],
            setup: function (o, i, r) { setups++; r(null, { c: {} }); }
        }] });
        const err = await rejects(create(config));
        check(/cyclic service port/.test(err.message), 'port ring reports a cyclic port error');
        check(/aPort|forwarded|bPort/.test(err.message), 'port ring names the offending service');
        check(/group 'a'|group 'b'/i.test(err.message), 'port ring names the group path');
        check(setups === 0, 'no setup ran for a port ring');
    }

    // ------------------------------------------------------------------
    // 5. A real consumer cycle between leaves in different groups is
    //    rejected before any setup.
    // ------------------------------------------------------------------
    {
        let setups = 0;
        const pa = leaf('pa', ['aOut'], ['bIn'], function () { setups++; return { aOut: {} }; });
        const pb = leaf('pb', ['bOut'], ['aIn'], function () { setups++; return { bOut: {} }; });
        const config = [
            { group: 'a', imports: { bIn: 'bOut' }, exports: { aOut: 'aOut' }, plugins: [pa] },
            { group: 'b', imports: { aIn: 'aOut' }, exports: { bOut: 'bOut' }, plugins: [pb] }
        ];
        const err = await rejects(create(config));
        check(/cyclic dependencies/.test(err.message), 'real cycle reports cyclic dependencies');
        check(/group 'a'|group 'b'/i.test(err.message), 'real cycle names plugin group paths');
        check(setups === 0, 'no setup ran for a real cycle');
    }

    // ------------------------------------------------------------------
    // 6. Missing port target is reported with group path and service name.
    // ------------------------------------------------------------------
    {
        let setupRan = false;
        const config = [{ group: 'g', imports: {}, exports: { pub: 'nope' }, plugins: [{
            packagePath: 'plugins/leaf', provides: ['leaf'], consumes: [],
            setup: function (o, i, r) { setupRan = true; r(null, { leaf: {} }); }
        }] }];
        const err = await rejects(create(config));
        check(/unknown service/.test(err.message), 'missing port target is rejected');
        check(/group 'g'/i.test(err.message) && /pub/.test(err.message),
            'missing port names group path and service');
        check(setupRan === false, 'no setup ran for a missing port target');
    }

    // ------------------------------------------------------------------
    // 7. Name conflicts inside a group are rejected before setup and name
    //    the group path and service.
    // ------------------------------------------------------------------
    {
        let setups = 0;
        const provider = {
            packagePath: 'plugins/provider', provides: ['cache'], consumes: [],
            setup: function (o, i, r) { setups++; r(null, { cache: {} }); }
        };
        const config = [{
            group: 'west',
            imports: { cache: 'topCache' },
            exports: {},
            plugins: [provider]
        }, {
            packagePath: 'plugins/top', provides: ['topCache'], consumes: [],
            setup: function (o, i, r) { setups++; r(null, { topCache: {} }); }
        }];
        const err = await rejects(create(config));
        check(/declared more than once/.test(err.message), 'provider/import conflict is rejected');
        check(/group 'west'/i.test(err.message) && /cache/.test(err.message),
            'conflict names group path and service');
        check(setups === 0, 'no setup ran on a name conflict');
    }

    {
        let setups = 0;
        const config = [{ group: 'twice', exports: {}, plugins: [
            { packagePath: 'plugins/p1', provides: ['d'], consumes: [], setup: function (o, i, r) { setups++; r(null, { d: {} }); } },
            { packagePath: 'plugins/p2', provides: ['d'], consumes: [], setup: function (o, i, r) { setups++; r(null, { d: {} }); } }
        ] }];
        const err = await rejects(create(config));
        check(/declared more than once/.test(err.message) && /group 'twice'/i.test(err.message) && /d/.test(err.message),
            'two local providers with the same name are rejected with group and service');
        check(setups === 0, 'no setup ran for duplicate providers');
    }

    // ------------------------------------------------------------------
    // 8. Async register: a consumer starts only after its provider registers,
    //    and receives the completed object.
    // ------------------------------------------------------------------
    {
        const order = [];
        const config = [{ group: 'async', exports: { out: 'out', pubData: 'data' }, plugins: [
            {
                packagePath: 'plugins/slow', provides: ['data'], consumes: [],
                setup: function (o, i, r) {
                    setTimeout(function () { order.push('provider'); r(null, { data: { value: 7 } }); }, 15);
                }
            },
            {
                packagePath: 'plugins/fast', provides: ['out'], consumes: ['data'],
                setup: function (o, i, r) {
                    order.push('consumer');
                    check(importsValue(i.data) === 7, 'consumer gets the completed provider object');
                    setTimeout(function () { order.push('consumer-done'); r(null, { out: { doubled: i.data.value * 2 } }); }, 1);
                }
            }
        ] }];
        function importsValue(data) { return data && data.value; }
        const app = await create(config);
        check(order[0] === 'provider', 'async provider registers before consumer starts');
        check(app.services.out.doubled === 14, 'consumer result uses the registered provider object');
        check(app.services.pubData.value === 7, 'provider service is exported under its public name');
        app.destroy();
    }

    // ------------------------------------------------------------------
    // 9. Groups cannot read parent, sibling, or cousin private tables.  The
    //    hub is reachable in a group only through an explicit import.
    // ------------------------------------------------------------------
    {
        let seenSecret = false;
        const config = [
            { group: 'left', exports: {}, plugins: [{
                packagePath: 'plugins/secret', provides: ['secret'], consumes: [],
                setup: function (o, i, r) { r(null, { secret: { value: 1 } }); }
            }] },
            { group: 'right', exports: {}, plugins: [{
                packagePath: 'plugins/peek', provides: ['peek'], consumes: ['secret'],
                setup: function (o, i, r) {
                    seenSecret = true;
                    r(null, { peek: {} });
                }
            }] }
        ];
        const err = await rejects(create(config));
        check(/not visible/.test(err.message) && /group 'right'/i.test(err.message) && /secret/.test(err.message),
            'sibling private service is rejected with group and service');
        check(seenSecret === false, 'the peeking plugin never ran');

        const hubConfig = [{ group: 'needsHub', imports: { bus: 'hub' }, exports: { hubUser: 'hubUser' }, plugins: [{
            packagePath: 'plugins/hubUser', provides: ['hubUser'], consumes: ['bus'],
            setup: function (o, i, r) {
                check(i.bus && typeof i.bus.on === 'function', 'imported hub reaches the group');
                r(null, { hubUser: {} });
            }
        }] }];
        const hubApp = await create(hubConfig);
        check(hubApp.services.hub && hubApp.services.hubUser, 'hub stays public at the root');
        hubApp.destroy();
    }

    // ------------------------------------------------------------------
    // 10. Runtime surface: only root public names, plugin events carry the
    //     real leaf and its scopePath.
    // ------------------------------------------------------------------
    {
        const pluginEvents = [];
        const config = [{ group: 'vis', exports: { publicThing: 'thing' }, plugins: [
            { packagePath: 'plugins/privateThing', provides: ['privateThing'], consumes: [],
              setup: function (o, i, r) { r(null, { privateThing: { id: 1 } }); } },
            { packagePath: 'plugins/thing', provides: ['thing'], consumes: [],
              setup: function (o, i, r) { r(null, { thing: { id: 2 } }); } }
        ] }];
        const app = await create(config);
        app.on('plugin', function (plugin) { pluginEvents.push(plugin); });
        check(typeof app.services.publicThing === 'object', 'exported service is visible');
        check(Object.keys(app.services).indexOf('thing') === -1 &&
              Object.keys(app.services).indexOf('privateThing') === -1,
              'implementation names are not visible at the root');
        check(Object.keys(app.pluginToPackage).join(',') === 'publicThing',
              'pluginToPackage holds only the public alias');
        // Re-run the app event capture on a fresh app, since plugin events
        // happen during startup before our listener in this scope.
        app.destroy();
        const pEvents = [];
        const config2 = [{ group: 'vis', exports: { publicThing: 'thing' }, plugins: [
            { packagePath: 'plugins/thing', provides: ['thing'], consumes: [],
              setup: function (o, i, r) { r(null, { thing: { id: 2 } }); } }
        ] }];
        const app2 = architect.createApp(config2, function () {});
        app2.on('plugin', function (plugin) { pEvents.push(plugin); });
        await new Promise(function (ok) { app2.once('ready', ok); });
        check(pEvents.length === 1 && pEvents[0].scopePath.join(',') === 'vis',
            'plugin event is for the real leaf and carries scopePath');
        app2.destroy();
    }

    // ------------------------------------------------------------------
    // 11. resolveConfig sync, callback, and createApp all accept groups
    //     with packagePath still resolved relative to the supplied base.
    // ------------------------------------------------------------------
    {
        const base = path.join(ROOT, 'demos', 'calculator');
        const config = [{ group: 'rel', imports: {}, exports: { relDb: 'database' }, plugins: [{ packagePath: './plugins/db' }] }];
        const sync = resolveSync(config, base);
        const asyncResolved = await resolveAsync(config, base);
        check(sync[0].plugins[0].setup === asyncResolved[0].plugins[0].setup,
            'grouped packagePath resolves identically for sync and callback forms');
        check(path.isAbsolute(sync[0].plugins[0].packagePath), 'resolution keeps an absolute packagePath');
        const app = await create(config);
        check(app.services.relDb && typeof app.services.relDb.get === 'function',
            'createApp starts a group using packagePath relative to the base');
        app.destroy();
    }

    // ------------------------------------------------------------------
    // 12. The group tree and import/export maps survive repeated resolution.
    // ------------------------------------------------------------------
    {
        const shared = { packagePath: DB_PACKAGE };
        const config = [
            { group: 'one', imports: { hubAlias: 'hub' }, exports: { oneDb: 'database' }, plugins: [shared] },
            { group: 'two', imports: {}, exports: { twoDb: 'database' }, plugins: [shared] }
        ];
        const importsBefore = Object.assign({}, config[0].imports);
        const exportsBefore = Object.assign({}, config[0].exports);
        resolveSync(config);
        const before = JSON.stringify({ imports: config[0].imports, exports: config[0].exports, plugins: config[0].plugins });
        await resolveAsync(config);
        const after = JSON.stringify({ imports: config[0].imports, exports: config[0].exports, plugins: config[0].plugins });
        check(JSON.stringify(importsBefore) === JSON.stringify(config[0].imports) &&
              JSON.stringify(exportsBefore) === JSON.stringify(config[0].exports),
            'imports/exports maps are not mutated by resolution');
        check(before.indexOf('scopePath') === -1 && after.indexOf('scopePath') === -1,
            'the shared plugin config object itself is not given a scopePath');
        const app = await create(config);
        check(shared === config[0].plugins[0],
            'the resolved module instance does not replace the shared config object');
        check(app.services.oneDb && app.services.twoDb,
            'the shared config still yields two working instances');
        app.destroy();
    }

    // ------------------------------------------------------------------
    // 13. loadAdditionalPlugins accepts groups: can import currently public
    //     services, cannot read old private ones, rejects duplicate root
    //     groups and public name collisions, and leaves the app usable.
    // ------------------------------------------------------------------
    {
        const config = [
            { group: 'existing', exports: { publicDb: 'database' }, plugins: [{ packagePath: DB_PACKAGE }] }
        ];
        resolveSync(config);
        let app = await create(config);
        let extraSetup = 0;

        // Cannot reach the private local name 'database' inside the old group.
        const privateErr = await rejects(loadAdditional(app, [{
            group: 'peek', imports: { d: 'database' }, exports: {},
            plugins: [{ packagePath: 'plugins/peek', provides: ['peek'], consumes: ['d'],
                setup: function (o, i, r) { extraSetup++; r(null, { peek: {} }); } }]
        }]));
        check(/imports unknown service/.test(privateErr.message) && /group 'peek'/i.test(privateErr.message),
            'additional group cannot read an old private service');
        check(extraSetup === 0, 'no setup ran for the rejected additional group');

        // Can import a currently public service and add a new public name.
        let extraApp = await loadAdditional(app, [{
            group: 'added', imports: { prev: 'publicDb' }, exports: { addedOut: 'addedOut' },
            plugins: [{
                packagePath: 'plugins/adder', provides: ['addedOut'], consumes: ['prev'],
                setup: function (o, i, r) {
                    extraSetup++;
                    check(i.prev && typeof i.prev.get === 'function', 'additional group imports an old public service');
                    r(null, { addedOut: { ok: true } });
                }
            }]
        }]);
        check(extraApp.services.addedOut.ok === true, 'additional group service is public');
        check(Object.keys(extraApp.services).indexOf('addedOut') !== -1, 'new public name appears in services');

        // Duplicate root group name.
        const groupErr = await rejects(loadAdditional(app, [{ group: 'existing', exports: {}, plugins: [] }]));
        check(/already exists/.test(groupErr.message) && /existing/.test(groupErr.message),
            'duplicate root group is rejected');

        // Public name collision.
        const nameErr = await rejects(loadAdditional(app, [{
            group: 'colliding', exports: { publicDb: 'other' },
            plugins: [{ packagePath: 'plugins/other', provides: ['other'], consumes: [],
                setup: function (o, i, r) { extraSetup++; r(null, { other: {} }); } }]
        }]));
        check(/declared more than once/.test(nameErr.message) && /publicDb/.test(nameErr.message),
            'colliding public service name is rejected');
        check(Object.keys(app.services).indexOf('other') === -1 &&
              typeof app.getService('publicDb').get === 'function',
            'the original app is still usable after rejected additional loads');
        app.services.publicDb.put('after-reject', { ok: 1 }, function () {});
        const value = await new Promise(function (ok) { app.services.publicDb.get('after-reject', ok); });
        check(value.ok === 1, 'the original service still works after rejections');
        app.destroy();
    }

    // ------------------------------------------------------------------
    // 14. Hub stays at the root and groups need an explicit import.
    // ------------------------------------------------------------------
    {
        let ran = false;
        const config = [{ group: 'noHub', exports: {}, plugins: [{
            packagePath: 'plugins/hubConsumer', provides: ['hubConsumer'], consumes: ['hub'],
            setup: function (o, i, r) { ran = true; r(null, { hubConsumer: {} }); }
        }] }];
        const err = await rejects(create(config));
        check(/group 'noHub'/i.test(err.message) && /hub/.test(err.message),
            'group without an explicit hub import is rejected');
        check(ran === false, 'no setup ran for the missing hub import');
    }
}

module.exports = { run: run };
