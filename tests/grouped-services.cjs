'use strict';

// Regression suite for composable group nodes in Architect configs.
//
// Exports async run(check), where check(condition, message) is the
// assertion counter supplied by task_support/run-target.cjs.  Every scenario
// drives the REAL architect entry points: resolveConfig (sync + callback),
// createApp and app.loadAdditionalPlugins.  No network and no installs.

const assert = require('node:assert/strict');
const path = require('node:path');
const ar = require('../architect');
const storeModule = require('./fixtures/plugins/mem-store');

const BASE = path.resolve(__dirname, '..');
const STORE_PKG = './tests/fixtures/plugins/mem-store';
const READER_PKG = './tests/fixtures/plugins/mem-reader';

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

function resolveSync(config) {
    return ar.resolveConfig(config, BASE);
}

function resolveAsync(config) {
    return new Promise(function (ok, no) {
        ar.resolveConfig(config, BASE, function (err, resolved) {
            if (err) return no(err);
            ok(resolved);
        });
    });
}

function startApp(config) {
    const app = ar.createApp(config);
    const serviceEvents = [];
    const pluginEvents = [];
    app.on('service', function (name, service, plugin) {
        serviceEvents.push({ name: name, service: service, scopePath: plugin.scopePath });
    });
    app.on('plugin', function (plugin) {
        pluginEvents.push(plugin);
    });
    const ready = new Promise(function (ok, no) {
        app.once('ready', function () { ok(app); });
        app.once('error', function (err) { no(err); });
    });
    return { app: app, ready: ready, serviceEvents: serviceEvents, pluginEvents: pluginEvents };
}

async function createReady(config) {
    const handle = startApp(config);
    await handle.ready;
    return handle;
}

// createApp with callback: compile/startup errors land here instead of throwing.
function createExpectError(config) {
    return new Promise(function (resolve) {
        ar.createApp(config, function (err) { resolve(err); });
    });
}

function loadAdditional(app, config) {
    return new Promise(function (ok, no) {
        app.loadAdditionalPlugins(config, function (err, result) {
            if (err) return no(err);
            ok(result);
        });
    });
}

function loadExpectError(app, config) {
    return new Promise(function (resolve) {
        app.loadAdditionalPlugins(config, function (err) { resolve(err); });
    });
}

function asCallback(fn) {
    return function () {
        const args = Array.prototype.slice.call(arguments);
        return new Promise(function (ok, no) {
            args.push(function (err, value) {
                if (err) return no(err);
                ok(value);
            });
            fn.apply(null, args);
        });
    };
}

function sortedKeys(obj) {
    return Object.keys(obj).sort();
}

// Wraps a resolved leaf setup so the test can observe the exact options
// (including scopePath) and the local imports keys the plugin receives.
function instrument(leaf, label, observed) {
    const original = leaf.setup;
    leaf.setup = function (options, imports, register) {
        observed.push({
            label: label,
            scopePath: Array.isArray(options.scopePath) ? options.scopePath.slice() : null,
            importsKeys: Object.keys(imports || {})
        });
        return original.call(this, options, imports, register);
    };
}

function twoStoreRaw(ids) {
    ids = ids || { west: 'west', east: 'east' };
    return [
        {
            group: 'west',
            exports: { westStore: 'store', westReader: 'reader' },
            plugins: [
                { packagePath: STORE_PKG, id: ids.west, initial: { seedW: { who: 'west' } } },
                { packagePath: READER_PKG }
            ]
        },
        {
            group: 'east',
            exports: { eastStore: 'store', eastReader: 'reader' },
            plugins: [
                { packagePath: STORE_PKG, id: ids.east, initial: { seedE: { who: 'east' } } },
                { packagePath: READER_PKG }
            ]
        }
    ];
}

// ---------------------------------------------------------------------------
// run(check)
// ---------------------------------------------------------------------------

async function run(check) {
    const liveApps = [];
    function track(handle) { liveApps.push(handle.app); return handle; }

    // -- 1. resolveConfig sync + callback both understand groups --------------
    {
        const raw = function () {
            return [
                {
                    group: 'west',
                    imports: { log: 'logger' },
                    exports: { westCache: 'cache' },
                    plugins: [{ packagePath: STORE_PKG, id: 'resolve-west' }]
                },
                { packagePath: READER_PKG }
            ];
        };

        const cfg = raw();
        const mapsBefore = JSON.stringify({
            groups: cfg.map(function (n) { return n.group; }),
            imports: cfg[0].imports,
            exports: cfg[0].exports
        });

        const syncCfg = resolveSync(cfg);
        const mapsAfter = JSON.stringify({
            groups: syncCfg.map(function (n) { return n.group; }),
            imports: syncCfg[0].imports,
            exports: syncCfg[0].exports
        });

        check(Array.isArray(syncCfg) && syncCfg[0].group === 'west', 'sync resolveConfig keeps the group node');
        check(syncCfg[0].imports.log === 'logger' && syncCfg[0].exports.westCache === 'cache',
            'sync resolveConfig preserves imports/exports direction (inner key -> parent, parent key -> inner)');
        check(mapsBefore === mapsAfter, 'resolveConfig does not mutate group tree or import/export maps');
        check(syncCfg[0].plugins[0].provides[0] === 'store',
            'package.json plugin.provides default is merged inside a group (sync)');
        check(typeof syncCfg[0].plugins[0].setup === 'function', 'sync resolveConfig loads the nested package setup');
        check(syncCfg[1].consumes[0] === 'store' && syncCfg[1].provides[0] === 'reader',
            'package.json consumes/provides defaults work for a root plugin (sync)');
        check(/tests[\/\\]fixtures[\/\\]plugins[\/\\]mem-store$/.test(syncCfg[0].plugins[0].packagePath),
            'packagePath resolves to the real module directory relative to the passed base, not a scope-faked path');

        const asyncCfg = await resolveAsync(raw());
        check(asyncCfg[0].group === 'west', 'callback resolveConfig keeps the group node');
        check(asyncCfg[0].plugins[0].provides[0] === 'store', 'package.json provides default merged (async)');
        check(asyncCfg[1].consumes[0] === 'store' && asyncCfg[1].provides[0] === 'reader',
            'package.json consumes/provides defaults work (async)');
        check(asyncCfg[0].plugins[0].setup === syncCfg[0].plugins[0].setup,
            'sync and async resolution load the same cached module/setup for the shared package');
    }

    // -- 2. Two instances of the same package + local names + isolation ------
    {
        const cfg = resolveSync(twoStoreRaw());
        const observed = [];
        instrument(cfg[0].plugins[0], 'west-store', observed);
        instrument(cfg[0].plugins[1], 'west-reader', observed);
        instrument(cfg[1].plugins[0], 'east-store', observed);
        instrument(cfg[1].plugins[1], 'east-reader', observed);

        const h = track(await createReady(cfg));
        const app = h.app;

        check(observed.length === 4, 'every leaf setup is invoked once per app instance');
        check(JSON.stringify(observed.map(function (o) { return o.label + ':' + o.scopePath.join('>'); })) ===
            JSON.stringify(['west-store:west', 'west-reader:west', 'east-store:east', 'east-reader:east']),
            'each leaf options.scopePath is the root->group name array; root leaves are [] (covered elsewhere)');
        check(observed[0].importsKeys.length === 0 && observed[2].importsKeys.length === 0,
            'store plugins keep their original local imports keys (none)');
        check(observed[1].importsKeys.length === 1 && observed[1].importsKeys[0] === 'store' &&
              observed[3].importsKeys[0] === 'store',
            'reader plugins still receive the original local imports key "store" in both groups');

        check(JSON.stringify(sortedKeys(app.services)) ===
            JSON.stringify(['eastReader', 'eastStore', 'hub', 'westReader', 'westStore']),
            'app.services exposes only root public names: ' + sortedKeys(app.services).join(','));
        check(app.services.store === undefined && app.services.reader === undefined,
            'private local names (store/reader) are not leaked onto app.services');
        assert.throws(function () { app.getService('store'); }, /not found/, 'getService rejects private name');

        const westStore = app.getService('westStore');
        const eastStore = app.getService('eastStore');
        check(westStore !== eastStore, 'two groups reusing one module get distinct service objects');

        const putW = asCallback(westStore.put);
        const putE = asCallback(eastStore.put);
        const snapW = asCallback(app.getService('westReader').snapshot);
        const snapE = asCallback(app.getService('eastReader').snapshot);
        await putW('w-rec', { name: 'west-record' });
        await putE('e-rec', { name: 'east-record' });
        const wSnap = await snapW();
        const eSnap = await snapE();
        check(wSnap.seedW && wSnap['w-rec'] && !wSnap.seedE && !wSnap['e-rec'],
            'west extension reads only its own store records: ' + JSON.stringify(wSnap));
        check(eSnap.seedE && eSnap['e-rec'] && !eSnap.seedW && !eSnap['w-rec'],
            'east extension reads only its own store records: ' + JSON.stringify(eSnap));

        check(h.serviceEvents.length === 4, 'exactly one service event per root public alias');
        const eventNames = h.serviceEvents.map(function (e) { return e.name; }).sort();
        check(JSON.stringify(eventNames) === JSON.stringify(['eastReader', 'eastStore', 'westReader', 'westStore']),
            'service events carry only root public names');
        h.serviceEvents.forEach(function (e) {
            check(e.service === app.getService(e.name), 'service event object is the published root service for ' + e.name);
        });
        const eventScope = {};
        h.serviceEvents.forEach(function (e) { eventScope[e.name] = e.scopePath.join('.'); });
        check(eventScope.westStore === 'west' && eventScope.westReader === 'west' &&
              eventScope.eastStore === 'east' && eventScope.eastReader === 'east',
            'service events carry the provider scopePath');

        check(h.pluginEvents.length === 4, 'plugin events fire once per real leaf (not per group)');
        h.pluginEvents.forEach(function (p) {
            check(Array.isArray(p.scopePath), 'plugin event leaf carries scopePath');
            check(typeof p.setup === 'function' && p.packagePath, 'plugin event targets the real leaf plugin');
        });

        const p2p = app.pluginToPackage;
        check(p2p.westStore && p2p.westStore.scopePath.join('.') === 'west' &&
              p2p.westStore.package === 'mem-store' && /mem-store$/.test(p2p.westStore.path),
            'pluginToPackage.westStore points at the real mem-store provider and records scopePath');
        check(p2p.westReader.scopePath.join('.') === 'west' && p2p.westReader.package === 'mem-reader',
            'pluginToPackage.westReader points at the real mem-reader provider');
        check(p2p.eastStore.scopePath.join('.') === 'east', 'pluginToPackage.eastStore records east scope');
        check(p2p.store === undefined && p2p.reader === undefined,
            'pluginToPackage has no private local-name aliases');
        check(JSON.stringify(app.packages['mem-store']) === JSON.stringify(['westStore', 'eastStore']),
            'packages[mem-store] lists only public aliases, in registration order: ' + JSON.stringify(app.packages['mem-store']));
        check(JSON.stringify(app.packages['mem-reader']) === JSON.stringify(['westReader', 'eastReader']),
            'packages[mem-reader] lists only public aliases');
        Object.keys(app.packages).forEach(function (pkg) {
            app.packages[pkg].forEach(function (name) {
                check(['westStore', 'westReader', 'eastStore', 'eastReader'].indexOf(name) !== -1,
                    'packages entries never contain private names (' + pkg + ':' + name + ')');
            });
        });

        const destroyedBefore = storeModule.destroyed.length;
        app.destroy();
        check(storeModule.destroyed.indexOf('west') !== -1 && storeModule.destroyed.indexOf('east') !== -1,
            'grouped leaf onDestroy hooks are still collected and called');
        app.destroy();
        check(storeModule.destroyed.length === destroyedBefore + 2, 'destroy() stays idempotent (destructors cleared)');
    }

    // -- 3. Nested groups, multi-level ports, two aliases same object --------
    {
        let cacheSetupCount = 0;
        let cacheObject = null;
        let outerUserSeen = null;
        let hubImport = null;
        const hubServiceEvents = [];

        const cfg = [
            {
                group: 'outer',
                imports: { outerLog: 'log' },
                exports: { outerCache: 'cacheA', outerCacheAlias: 'cacheB', outerUser: 'userSvc' },
                plugins: [
                    {
                        group: 'inner',
                        exports: { cacheA: 'cache', cacheB: 'cache' },
                        plugins: [
                            {
                                packagePath: 'inline/inner-cache',
                                provides: ['cache'],
                                consumes: [],
                                setup: function (options, imports, register) {
                                    cacheSetupCount++;
                                    check(options.scopePath.join('/') === 'outer/inner',
                                        'deeply nested leaf scopePath is outer/inner');
                                    cacheObject = { kind: 'cache', n: 7 };
                                    register(null, { cache: cacheObject });
                                }
                            }
                        ]
                    },
                    {
                        packagePath: 'inline/outer-user',
                        provides: ['userSvc'],
                        consumes: ['cacheA', 'outerLog'],
                        setup: function (options, imports, register) {
                            outerUserSeen = {
                                cache: imports.cacheA,
                                log: imports.outerLog,
                                scopePath: options.scopePath.slice()
                            };
                            register(null, {
                                userSvc: { cacheN: imports.cacheA.n, logTag: imports.outerLog.tag }
                            });
                        }
                    }
                ]
            },
            // Root plugin declared AFTER the group that imports it (forward ref).
            {
                packagePath: 'inline/root-log',
                provides: ['log'],
                consumes: [],
                setup: function (options, imports, register) {
                    check(options.scopePath.length === 0, 'root plugin scopePath is an empty array');
                    register(null, { log: { tag: 'root-log' } });
                }
            },
            {
                group: 'hubUser',
                imports: { hub: 'hub' },
                exports: { hubProbe: 'hubProbe' },
                plugins: [
                    {
                        packagePath: 'inline/hub-probe',
                        provides: ['hubProbe'],
                        consumes: ['hub'],
                        setup: function (options, imports, register) {
                            hubImport = imports.hub;
                            imports.hub.on('service', function (name) { hubServiceEvents.push(name); });
                            register(null, { hubProbe: { ok: true } });
                        }
                    }
                ]
            }
        ];

        const h = track(await createReady(cfg));
        const app = h.app;

        check(cacheSetupCount === 1, 'private nested cache setup runs exactly once despite two export aliases');
        check(app.getService('outerCache') === cacheObject, 'outerCache multi-level port is the real cache object');
        check(app.getService('outerCacheAlias') === cacheObject,
            'outerCacheAlias (second export name) is the SAME object, no re-setup');
        check(app.services.cache === undefined && app.services.cacheA === undefined && app.services.cacheB === undefined,
            'inner and middle-layer port names stay private; only root exports are visible');
        check(app.getService('outerUser').cacheN === 7,
            'outer direct plugin sees a service exported by its direct child group through the port');
        check(app.getService('outerUser').logTag === 'root-log',
            'group import resolves a root service declared later in the config');
        check(outerUserSeen.cache === cacheObject, 'child-port import delivers the terminal provider object');
        check(JSON.stringify(outerUserSeen.scopePath) === JSON.stringify(['outer']),
            'outer direct leaf scopePath is ["outer"]');

        const p2p = app.pluginToPackage;
        check(JSON.stringify(p2p.outerCache.scopePath) === JSON.stringify(['outer', 'inner']),
            'outerCache pluginToPackage records the actual deep provider scopePath');
        check(JSON.stringify(p2p.outerCacheAlias.scopePath) === JSON.stringify(['outer', 'inner']),
            'outerCacheAlias records the same deep provider');
        check(JSON.stringify(p2p.outerUser.scopePath) === JSON.stringify(['outer']),
            'outerUser provider scopePath');
        check(JSON.stringify(p2p.hubProbe.scopePath) === JSON.stringify(['hubUser']),
            'hubUser export provider scopePath');

        const innerPlugin = h.pluginEvents.filter(function (p) { return p.packagePath === 'inline/inner-cache'; })[0];
        check(innerPlugin && JSON.stringify(innerPlugin.scopePath) === JSON.stringify(['outer', 'inner']),
            'plugin event for the deep leaf carries scopePath ["outer","inner"]');

        check(hubImport === app.services.hub && typeof hubImport.on === 'function',
            'hub is passed into a group only via explicit imports and remains the root hub object');
        check(hubServiceEvents.length > 0, 'hub.on bridges group plugins to root service events');
    }

    // -- 4. The spec's group-level pseudo-cycle resolves at leaf level ------
    {
        const order = [];
        let growImports = null;
        let finishImports = null;
        let seedObject = null;

        const cfg = [
            {
                group: 'left',
                imports: { rightInput: 'rightOut' },
                exports: { leftSeed: 'seed', leftDone: 'leftDone' },
                plugins: [
                    {
                        packagePath: 'inline/left-seed',
                        provides: ['seed'],
                        consumes: [],
                        setup: function (options, imports, register) {
                            order.push('seed');
                            seedObject = { name: 'seed', origin: 'left' };
                            register(null, { seed: seedObject });
                        }
                    },
                    {
                        packagePath: 'inline/left-finish',
                        provides: ['leftDone'],
                        consumes: ['rightInput'],
                        setup: function (options, imports, register) {
                            order.push('finish');
                            finishImports = imports;
                            register(null, {
                                leftDone: { done: true, sawRight: imports.rightInput && imports.rightInput.tag }
                            });
                        }
                    }
                ]
            },
            {
                group: 'right',
                imports: { leftInput: 'leftSeed' },
                exports: { rightOut: 'rightOut' },
                plugins: [
                    {
                        packagePath: 'inline/right-grow',
                        provides: ['rightOut'],
                        consumes: ['leftInput'],
                        setup: function (options, imports, register) {
                            order.push('grow');
                            growImports = imports;
                            register(null, { rightOut: { tag: 'right-out', seed: imports.leftInput } });
                        }
                    }
                ]
            }
        ];

        const h = track(await createReady(cfg));
        const app = h.app;

        check(JSON.stringify(order) === JSON.stringify(['seed', 'grow', 'finish']),
            'boundary pseudo-cycle starts leaves in real dependency order seed,grow,finish; actual: ' + order.join(','));
        check(growImports.leftInput === app.getService('leftSeed'),
            'right.grow consumes leftSeed imported as leftInput and gets the root-exported object');
        check(growImports.leftInput === seedObject, 'grow receives the exact seed object through the alias chain');
        check(finishImports.rightInput === app.getService('rightOut'),
            'left.finish consumes rightOut imported as rightInput after grow registered');
        check(app.getService('rightOut').seed === seedObject, 'rightOut forwards the seed alias object');
        check(app.getService('leftDone').sawRight === 'right-out',
            'finish generated leftDone from the real grow output and it is exported');

        check(JSON.stringify(sortedKeys(app.services)) ===
            JSON.stringify(['hub', 'leftDone', 'leftSeed', 'rightOut']),
            'pseudo-cycle app root surface is exactly the three exported names + hub: ' + sortedKeys(app.services).join(','));
        check(app.services.seed === undefined && app.services.rightInput === undefined &&
              app.services.leftInput === undefined, 'group-private/local port names are not public');

        const scopeByPkg = {};
        h.pluginEvents.forEach(function (p) { scopeByPkg[p.packagePath] = p.scopePath.join('.'); });
        check(scopeByPkg['inline/left-seed'] === 'left' &&
              scopeByPkg['inline/left-finish'] === 'left' &&
              scopeByPkg['inline/right-grow'] === 'right',
            'pseudo-cycle plugin events carry correct scopePaths');
    }

    // -- 5. Pre-setup rejection: port rings, missing ports, real cycles, ---
    //    conflicts and bad group names --------------------------------------
    {
        // 5a. Two-group port-only idle ring (imports/exports forward forever).
        let ringRan = 0;
        const ringCfg = [
            {
                group: 'cycleA', imports: { q: 'r' }, exports: { p: 'q' },
                plugins: [{ packagePath: 'inline/ring-a', provides: [], consumes: [], setup: function () { ringRan++; } }]
            },
            {
                group: 'cycleB', imports: { s: 'p' }, exports: { r: 's' },
                plugins: [{ packagePath: 'inline/ring-b', provides: [], consumes: [], setup: function () { ringRan++; } }]
            }
        ];
        const ringErr = await createExpectError(ringCfg);
        check(ringErr instanceof Error, 'two-group port ring rejects createApp with an error');
        check(/cycle/i.test(ringErr.message) && ringErr.message.includes('cycleA') && ringErr.message.includes('cycleB'),
            'port ring error names concrete group paths cycleA/cycleB: ' + (ringErr && ringErr.message));
        ['"p"', '"q"', '"r"', '"s"'].forEach(function (name) {
            check(ringErr.message.includes(name), 'port ring error names service ' + name);
        });
        check(ringRan === 0, 'no setup runs for a port-only ring');

        // 5b. Minimal single-group port ring.
        let selfRingRan = 0;
        const selfRingCfg = [
            {
                group: 'selfRing', imports: { x: 'y' }, exports: { y: 'x' },
                plugins: [{ packagePath: 'inline/self-ring', provides: [], consumes: [], setup: function () { selfRingRan++; } }]
            }
        ];
        const selfErr = await createExpectError(selfRingCfg);
        check(selfErr instanceof Error && selfErr.message.includes('selfRing') &&
              selfErr.message.includes('"x"') && selfErr.message.includes('"y"'),
            'single-group port ring reports group path and x/y names');
        check(selfRingRan === 0, 'no setup runs for self port ring');

        // 5c. Export target that does not exist inside the group.
        let missingExportRan = 0;
        const missingExportCfg = [
            {
                group: 'ghostGroup', exports: { out: 'ghost' },
                plugins: [{ packagePath: 'inline/ghost', provides: [], consumes: [], setup: function () { missingExportRan++; } }]
            }
        ];
        const missingExportErr = await createExpectError(missingExportCfg);
        check(missingExportErr instanceof Error && missingExportErr.message.includes('ghostGroup') &&
              missingExportErr.message.includes('ghost'),
            'missing export target reports group path ghostGroup and service ghost');
        check(missingExportRan === 0, 'no setup runs for missing export target');

        // 5d. Import parent name that does not exist at the parent layer.
        let missingImportRan = 0;
        const missingImportCfg = [
            {
                group: 'noParent', imports: { k: 'absentParent' },
                plugins: [{ packagePath: 'inline/no-parent', provides: ['local'], consumes: [], setup: function () { missingImportRan++; } }]
            }
        ];
        const missingImportErr = await createExpectError(missingImportCfg);
        check(missingImportErr instanceof Error && missingImportErr.message.includes('noParent') &&
              missingImportErr.message.includes('absentParent'),
            'missing import parent reports group path noParent and parent service absentParent');
        check(missingImportRan === 0, 'no setup runs for missing import target');

        // 5e. Real leaf consumption cycle across two groups.
        let realCycleRan = 0;
        const realCycleCfg = [
            {
                group: 'alpha', imports: { betaB: 'betaB' }, exports: { alphaA: 'alphaA' },
                plugins: [{
                    packagePath: 'inline/alpha-pa', provides: ['alphaA'], consumes: ['betaB'],
                    setup: function (o, i, r) { realCycleRan++; r(null, { alphaA: {} }); }
                }]
            },
            {
                group: 'beta', imports: { alphaA: 'alphaA' }, exports: { betaB: 'betaB' },
                plugins: [{
                    packagePath: 'inline/beta-pb', provides: ['betaB'], consumes: ['alphaA'],
                    setup: function (o, i, r) { realCycleRan++; r(null, { betaB: {} }); }
                }]
            }
        ];
        const realCycleErr = await createExpectError(realCycleCfg);
        check(realCycleErr instanceof Error && /cyclic dependency between real leaf plugins/i.test(realCycleErr.message),
            'real consumption cycle is reported as a leaf-level cycle (not a fictional group ring)');
        check(realCycleErr.message.includes('alpha') && realCycleErr.message.includes('beta'),
            'real cycle error names the concrete group paths alpha/beta');
        check(realCycleErr.message.includes('alphaA') && realCycleErr.message.includes('betaB'),
            'real cycle error names the concrete services alphaA/betaB');
        check(realCycleRan === 0, 'no setup runs for a real consumption cycle');

        // 5f. Triple collision: provider + child export port + explicit import.
        let conflictRan = 0;
        const conflictCfg = [
            {
                group: 'west',
                imports: { cache: 'rootCache' },
                exports: { westOut: 'cache' },
                plugins: [
                    {
                        packagePath: 'inline/west-provider', provides: ['cache'], consumes: [],
                        setup: function () { conflictRan++; }
                    },
                    {
                        group: 'child',
                        exports: { cache: 'innerCache' },
                        plugins: [{
                            packagePath: 'inline/child-provider', provides: ['innerCache'], consumes: [],
                            setup: function () { conflictRan++; }
                        }]
                    }
                ]
            },
            {
                packagePath: 'inline/root-cache', provides: ['rootCache'], consumes: [],
                setup: function () { conflictRan++; }
            }
        ];
        const conflictErr = await createExpectError(conflictCfg);
        check(conflictErr instanceof Error && /conflicts inside group path \["west"\]/.test(conflictErr.message) &&
              conflictErr.message.includes('"cache"'),
            'same-name provider/export/import conflict reports group path west and service cache: ' +
            (conflictErr && conflictErr.message));
        check(/direct plugin provides|export port|imports key/.test(conflictErr.message),
            'conflict message lists the competing binding sources');
        check(conflictRan === 0, 'no setup runs when scope names conflict');

        // 5g. Invalid and duplicate group names.
        const badNameErr = await createExpectError([{ group: '1bad-name', plugins: [] }]);
        check(badNameErr instanceof Error && /Invalid group name/.test(badNameErr.message) &&
              badNameErr.message.includes('1bad-name'), 'group name must start with a letter');

        const dupGroupErr = await createExpectError([
            { group: 'dup', plugins: [] },
            { group: 'dup', plugins: [] }
        ]);
        check(dupGroupErr instanceof Error && /Duplicate group name/.test(dupGroupErr.message) &&
              dupGroupErr.message.includes('dup'), 'sibling group names must be unique');

        // 5h. A group cannot consume hub unless it explicitly imports it.
        const hubHiddenErr = await createExpectError([
            {
                group: 'hubThief',
                plugins: [{
                    packagePath: 'inline/hub-thief', provides: ['x'], consumes: ['hub'],
                    setup: function (o, i, r) { r(null, { x: {} }); }
                }]
            }
        ]);
        check(hubHiddenErr instanceof Error && hubHiddenErr.message.includes('hubThief') &&
              hubHiddenErr.message.includes('"hub"'),
            'hub is not implicitly visible inside groups without an explicit import');
    }

    // -- 6. Asynchronous register: dependents wait for the provider object ----
    {
        const order = [];
        let consumerSaw = null;
        const cfg = [
            {
                group: 'asyncProvider',
                exports: { asyncSvc: 'asyncSvc' },
                plugins: [{
                    packagePath: 'inline/async-provider', provides: ['asyncSvc'], consumes: [],
                    setup: function (options, imports, register) {
                        order.push('provider-setup');
                        setTimeout(function () {
                            order.push('provider-register');
                            register(null, { asyncSvc: { answer: 42, who: 'async' } });
                        }, 25);
                    }
                }]
            },
            {
                group: 'asyncConsumer',
                imports: { asyncIn: 'asyncSvc' },
                exports: { asyncOut: 'seen' },
                plugins: [{
                    packagePath: 'inline/async-consumer', provides: ['seen'], consumes: ['asyncIn'],
                    setup: function (options, imports, register) {
                        order.push('consumer-setup');
                        consumerSaw = imports.asyncIn;
                        register(null, { seen: { answer: imports.asyncIn && imports.asyncIn.answer } });
                    }
                }]
            }
        ];

        const started = Date.now();
        const h = track(await createReady(cfg));
        const elapsed = Date.now() - started;
        const app = h.app;

        check(order.indexOf('provider-setup') !== -1 && order.indexOf('consumer-setup') !== -1,
            'both async scenario leaves ran');
        check(order.indexOf('provider-register') < order.indexOf('consumer-setup'),
            'consumer setup starts only after the asynchronous provider register completes; order=' + order.join(','));
        check(consumerSaw && consumerSaw.answer === 42,
            'async consumer received the fully registered provider object (answer=42)');
        check(app.getService('asyncOut').answer === 42, 'async dependency result exported through the group');
        const asyncEvent = h.serviceEvents.filter(function (e) { return e.name === 'asyncSvc'; })[0];
        check(asyncEvent && asyncEvent.service && asyncEvent.service.answer === 42,
            'async service event emits the correct object after delayed register');
        check(elapsed >= 20, 'test genuinely waited for the asynchronous register (' + elapsed + 'ms)');
    }

    // -- 7. loadAdditionalPlugins with groups + collision/isolation rules ---
    {
        const baseCfg = resolveSync([
            {
                group: 'core',
                exports: { coreStore: 'store', coreReader: 'reader' },
                plugins: [
                    { packagePath: STORE_PKG, id: 'core', initial: { coreSeed: { n: 1 } } },
                    { packagePath: READER_PKG }
                ]
            }
        ]);
        const h = track(await createReady(baseCfg));
        const app = h.app;
        const lateServiceEvents = [];
        app.on('service', function (name) { lateServiceEvents.push(name); });

        // 7a. A new group imports a service already public on the app.
        let extraRan = 0;
        let extraImportIdentity = false;
        const extraCfg = [
            {
                group: 'extra',
                imports: { store: 'coreStore' },
                exports: { extraSvc: 'extra' },
                plugins: [{
                    packagePath: 'inline/extra-user', provides: ['extra'], consumes: ['store'],
                    setup: function (options, imports, register) {
                        extraRan++;
                        extraImportIdentity = (imports.store === app.getService('coreStore'));
                        register(null, { extra: { via: 'coreStore' } });
                    }
                }]
            }
        ];
        const loadedApp = await loadAdditional(app, extraCfg);
        check(loadedApp === app, 'loadAdditionalPlugins resolves with the same app instance');
        check(extraRan === 1, 'additional group leaf setup ran once');
        check(extraImportIdentity === true, 'new group imports the live root-public coreStore object');
        check(app.getService('extraSvc') && app.getService('extraSvc').via === 'coreStore',
            'additional group public service is available');
        check(lateServiceEvents.indexOf('extraSvc') !== -1, 'service event fires for the added public alias');

        // 7b. Duplicate root group name is rejected before setup.
        let dupGroupRan = 0;
        const dupGroupErr = await loadExpectError(app, [
            {
                group: 'core',
                plugins: [{
                    packagePath: 'inline/dup-core-group', provides: [], consumes: [],
                    setup: function () { dupGroupRan++; }
                }]
            }
        ]);
        check(dupGroupErr instanceof Error && /Duplicate group name/.test(dupGroupErr.message) &&
              dupGroupErr.message.includes('core'),
            'loadAdditional rejects a duplicate root group name with path/name');
        check(dupGroupRan === 0, 'duplicate additional group setup did not run');

        // 7c. New public service colliding with an existing one is rejected.
        let dupSvcRan = 0;
        const dupSvcErr = await loadExpectError(app, [
            {
                group: 'clash',
                exports: { coreStore: 'privateX' },
                plugins: [{
                    packagePath: 'inline/clash-group-leaf', provides: ['privateX'], consumes: [],
                    setup: function () { dupSvcRan++; }
                }]
            }
        ]);
        check(dupSvcErr instanceof Error && dupSvcErr.message.includes('coreStore') && /conflict|already|exists|duplicate/i.test(dupSvcErr.message),
            'loadAdditional rejects a new public alias colliding with coreStore: ' + (dupSvcErr && dupSvcErr.message));
        check(dupSvcRan === 0, 'colliding additional plugin setup did not run');

        let dupRootLeafRan = 0;
        const dupRootLeafErr = await loadExpectError(app, [
            {
                packagePath: 'inline/root-clash-leaf', provides: ['extraSvc'], consumes: [],
                setup: function () { dupRootLeafRan++; }
            }
        ]);
        check(dupRootLeafErr instanceof Error && dupRootLeafErr.message.includes('extraSvc'),
            'loadAdditional rejects a root leaf providing an existing public service name');
        check(dupRootLeafRan === 0, 'colliding root leaf setup did not run');

        // 7d. A new group cannot reach an old group's PRIVATE name.
        let snoopRan = 0;
        const snoopErr = await loadExpectError(app, [
            {
                group: 'snoop',
                imports: { cache: 'store' },
                plugins: [{
                    packagePath: 'inline/snoop-leaf', provides: ['snoopOut'], consumes: ['cache'],
                    setup: function (o, i, r) { snoopRan++; r(null, { snoopOut: {} }); }
                }]
            }
        ]);
        check(snoopErr instanceof Error && snoopErr.message.includes('snoop') &&
              snoopErr.message.includes('"store"'),
            'additional group cannot import old group private "store"; error names snoop/store: ' +
            (snoopErr && snoopErr.message));
        check(snoopRan === 0, 'snooping additional setup did not run');

        // 7e. The original app stays fully usable after all rejected loads.
        const putCore = asCallback(app.getService('coreStore').put);
        const snapCore = asCallback(app.getService('coreReader').snapshot);
        await putCore('after-failure', { ok: true });
        const coreSnap = await snapCore();
        check(coreSnap.coreSeed && coreSnap['after-failure'] && coreSnap['after-failure'].ok === true,
            'original core app still reads/writes after rejected additional loads: ' + JSON.stringify(coreSnap));
        check(app.getService('coreStore') === app.services.coreStore &&
              app.getService('extraSvc') && app.getService('extraSvc').via === 'coreStore',
            'accepted additional service and original services remain intact');
        check(app.services.clash === undefined && app.services.snoopOut === undefined &&
              app.services.privateX === undefined, 'rejected loads published nothing');
        app.destroy();
        check(storeModule.destroyed.indexOf('core') !== -1, 'base grouped app onDestroy still fires after additional loads');
    }

    // -- 8. Original flat configuration still works, scopePath = [] ---------
    {
        let flatHub = null;
        const cfg = resolveSync([
            { packagePath: STORE_PKG, id: 'flat', initial: { flatSeed: { n: 9 } } },
            { packagePath: READER_PKG },
            {
                packagePath: 'inline/flat-hub', provides: ['hubEcho'], consumes: ['hub'],
                setup: function (options, imports, register) {
                    check(Array.isArray(options.scopePath) && options.scopePath.length === 0,
                        'flat root plugin options.scopePath is []');
                    flatHub = imports.hub;
                    register(null, { hubEcho: { ok: true } });
                }
            }
        ]);
        const h = track(await createReady(cfg));
        const app = h.app;

        check(JSON.stringify(sortedKeys(app.services)) ===
            JSON.stringify(['hub', 'hubEcho', 'reader', 'store']),
            'flat config keeps the historical root service names: ' + sortedKeys(app.services).join(','));
        const snap = await asCallback(app.getService('reader').snapshot)();
        check(snap.flatSeed && snap.flatSeed.n === 9, 'flat mem-reader works against flat store');
        check(flatHub === app.services.hub, 'flat root plugins still receive the built-in hub');
        check(h.pluginEvents.length === 3 && h.pluginEvents.every(function (p) {
            return Array.isArray(p.scopePath) && p.scopePath.length === 0;
        }), 'every flat plugin event carries scopePath []');
        check(JSON.stringify(app.pluginToPackage.store.scopePath) === '[]',
            'pluginToPackage for a flat provider records scopePath []');
        check(JSON.stringify(app.packages['mem-store']) === JSON.stringify(['store']),
            'flat packages bookkeeping uses the original provided name');
        app.destroy();
        check(storeModule.destroyed.indexOf('flat') !== -1, 'flat store onDestroy still fires');
    }

    // -- 9. Same resolved tree instantiated twice; maps never mutated -------
    {
        const cfg = resolveSync(twoStoreRaw({ west: 'mw', east: 'me' }));
        const snapshot = JSON.stringify(cfg.map(function (n) {
            return { group: n.group, imports: n.imports, exports: n.exports };
        }));

        const h1 = track(await createReady(cfg));
        const h2 = track(await createReady(cfg));

        check(h1.app !== h2.app, 'same resolved config can create two independent app instances');
        check(h1.app.getService('westStore') !== h2.app.getService('westStore'),
            'two instances have independent runtime service objects');
        check(JSON.stringify(cfg.map(function (n) {
            return { group: n.group, imports: n.imports, exports: n.exports };
        })) === snapshot, 'group tree and imports/exports maps are unchanged by resolution and instantiation');
        check(cfg[0].plugins[0].scopePath.join('.') === 'west' &&
              cfg[1].plugins[0].scopePath.join('.') === 'east',
            'scopePath stamping is deterministic across repeated compilation');
        check(storeModule.instances.filter(function (id) { return id === 'mw'; }).length === 2 &&
              storeModule.instances.filter(function (id) { return id === 'me'; }).length === 2,
            'the shared package setup runs once per group per app instance (2 apps x 2 groups)');

        const snap1 = await asCallback(h1.app.getService('westReader').snapshot)();
        const snap2 = await asCallback(h2.app.getService('eastReader').snapshot)();
        check(snap1.seedW && !snap2.seedW, 'instances from one resolved tree keep separate data');
        h1.app.destroy();
        h2.app.destroy();
    }

    // -- 10. String shortcuts inside groups, plugin-less port groups and the
    //       requested example artifact ---------------------------------------
    {
        const fs = require('node:fs');

        // A bare package-path string inside a group's plugins array goes
        // through the same sync resolution and keeps working as a leaf.
        const stringCfg = resolveSync([
            {
                group: 'strGroup',
                exports: { demoDb: 'database' },
                plugins: ['./demos/calculator/plugins/db']
            }
        ]);
        check(stringCfg[0].plugins[0].packagePath.indexOf('demos/calculator/plugins/db') !== -1 &&
              typeof stringCfg[0].plugins[0].setup === 'function',
            'string shortcut inside a group is resolved relative to base');
        const h10 = track(await createReady(stringCfg));
        check(JSON.stringify(sortedKeys(h10.app.services)) === JSON.stringify(['demoDb', 'hub']),
            'string-shortcut grouped leaf publishes only the exported alias');
        const db = h10.app.getService('demoDb');
        // The original demo db uses result-only callbacks: get(key, cb) -> cb(value).
        const demoUser = await new Promise(function (ok) { db.get('tim', ok); });
        check(demoUser && demoUser.password === 'noderocks', 'original demo db package works through a group port');
        check(JSON.stringify(h10.app.pluginToPackage.demoDb.scopePath) === JSON.stringify(['strGroup']),
            'string-resolved grouped leaf records scopePath');
        h10.app.destroy();

        // A group that only forwards ports (no plugins array at all) still
        // participates in alias-cycle validation and cannot hang.
        const bareRingErr = await createExpectError([
            { group: 'bareRing', imports: { x: 'y' }, exports: { y: 'x' } }
        ]);
        check(bareRingErr instanceof Error && bareRingErr.message.includes('bareRing'),
            'plugin-less pure port ring is rejected with the group path');

        const examplePath = path.join(BASE, 'examples', 'grouped-services.cjs');
        check(fs.statSync(examplePath).isFile() && fs.readFileSync(examplePath, 'utf8').trim().length > 0,
            'examples/grouped-services.cjs exists and is non-empty');
        const exampleSource = fs.readFileSync(examplePath, 'utf8');
        check(exampleSource.includes("group: 'west'") && exampleSource.includes("group: 'east'") &&
              exampleSource.includes('createApp'), 'example starts two groups and drives createApp');
    }

    // Clean up any apps whose destructors are still pending (inline plugins).
    liveApps.forEach(function (app) { try { app.destroy(); } catch (e) { /* already destroyed */ } });

    check(true, 'grouped-services run completed all sections');
}

// Allow direct execution for manual debugging: node tests/grouped-services.cjs
if (require.main === module) {
    run(function (condition, message) {
        if (!condition) throw new assert.AssertionError({ message: message || 'check failed' });
        console.log('  ok -', message);
    }).then(function () {
        console.log('GROUPED_TEST_DIRECT_OK');
    }).catch(function (err) {
        console.error(err);
        process.exitCode = 1;
    });
}

module.exports = { run: run };
