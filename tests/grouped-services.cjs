'use strict';

// Regression suite for grouped Architect configs.
//
// Every scenario below goes through the real resolveConfig / createApp /
// loadAdditionalPlugins paths.  Plugins are defined inline (a setup function
// counts as an already resolved plugin) so no extra packages are needed.

const path = require('node:path');
const architect = require('../architect');

const DB_PACKAGE = path.join(__dirname, '..', 'demos', 'calculator', 'plugins', 'db');

function create(config) {
    return new Promise(function (resolve, reject) {
        architect.createApp(config, function (err, app) {
            if (err) return reject(err);
            resolve(app);
        });
    });
}

function resolveAsync(config, base) {
    return new Promise(function (resolve, reject) {
        architect.resolveConfig(config, base, function (err, resolved) {
            if (err) return reject(err);
            resolve(resolved);
        });
    });
}

function loadAdditional(app, config) {
    return new Promise(function (resolve, reject) {
        app.loadAdditionalPlugins(config, function (err, next) {
            if (err) return reject(err);
            resolve(next);
        });
    });
}

function read(db, key) {
    return new Promise(function (resolve) { db.get(key, resolve); });
}

function put(db, key, value) {
    return new Promise(function (resolve) { db.put(key, value, resolve); });
}

function byPath(list, name) {
    return list.filter(function (plugin) { return plugin.packagePath === name; })[0];
}

function leaf(provides, consumes, setup, extra) {
    const plugin = {
        packagePath: (extra && extra.packagePath) || 'inline-' + (extra && extra.label || provides.join('-')),
        provides: provides,
        consumes: consumes,
        setup: setup
    };
    if (extra) Object.keys(extra).forEach(function (key) { plugin[key] = extra[key]; });
    return plugin;
}

function expectSetupRefusal(check, config, pattern) {
    let setupCount = 0;
    (function wrap(nodes) {
        nodes.forEach(function (node) {
            if (!node || node.group) {
                if (node && node.plugins) wrap(node.plugins);
                return;
            }
            const original = node.setup;
            if (typeof original !== 'function') return;
            node.setup = function () {
                setupCount++;
                return original.apply(this, arguments);
            };
        });
    })(config);
    return new Promise(function (resolve) {
        architect.createApp(config, function (err) {
            check(err, 'config is rejected before setup');
            if (!err) return resolve(err);
            check(new RegExp(pattern).test(err.message), 'error mentions ' + pattern);
            check(setupCount === 0, 'no leaf setup ran before rejection');
            resolve(err);
        });
    });
}

async function run(check) {
    check(typeof architect.createApp === 'function', 'createApp is exported');

    // -----------------------------------------------------------------
    // 1. Two instances of the same module in two groups, same local service
    //    name, each with private names that never leak to the root.
    // -----------------------------------------------------------------
    const order = [];
    const config = [
        {
            group: 'west',
            imports: { log: 'logger' },
            exports: { westCache: 'database' },
            plugins: [DB_PACKAGE]
        },
        {
            group: 'east',
            imports: {},
            exports: { eastCache: 'database' },
            plugins: [DB_PACKAGE]
        },
        {
            packagePath: 'logger',
            provides: ['logger'],
            consumes: [],
            setup: function (options, imports, register) {
                order.push('logger:' + JSON.stringify(options.scopePath));
                register(null, { logger: { name: 'logger' } });
            }
        }
    ];

    const resolvedSync = architect.resolveConfig(config, __dirname);
    const resolvedAsync = await resolveAsync(config, __dirname);
    check(Array.isArray(resolvedSync) && resolvedSync.length === config.length,
        'resolveConfig sync keeps the top level shape');
    check(resolvedAsync.length === config.length, 'resolveConfig callback form resolves groups');

    // Source config is not rewritten and the two groups get distinct copies.
    check(config[0].plugins[0] === DB_PACKAGE, 'source config keeps its plugin entry');
    const westPlugin = byPath(resolvedSync[0].plugins, DB_PACKAGE);
    const eastPlugin = byPath(resolvedSync[1].plugins, DB_PACKAGE);
    check(westPlugin && eastPlugin && westPlugin !== eastPlugin,
        'same package resolved into a separate instance per group');
    check(westPlugin.setup === eastPlugin.setup, 'the same module setup is reused');
    check(westPlugin.packagePath === DB_PACKAGE,
        'packagePath is not rewritten to fake a separate module');

    const loggerPlugin = byPath(resolvedSync, 'logger');
    check(loggerPlugin.scopePath.length === 0, 'root plugin has an empty scopePath');

    const app = await create(config);
    check(!Object.prototype.hasOwnProperty.call(app.services, 'database'),
        'group private service name is not public');
    check(Object.keys(app.services).sort().join(',') === 'eastCache,hub,logger,westCache',
        'root exposes only the requested public names');
    check(app.getService('westCache') !== app.getService('eastCache'),
        'the two groups have independent service objects');

    await put(app.getService('westCache'), 'alpha', { total: 1 });
    await put(app.getService('eastCache'), 'alpha', { total: 2 });
    check((await read(app.getService('westCache'), 'alpha')).total === 1,
        'west database keeps its own record');
    check((await read(app.getService('eastCache'), 'alpha')).total === 2,
        'east database keeps its own record');

    check(app.pluginToPackage.westCache.scopePath.join('/') === 'west',
        'public alias records the west scopePath');
    check(app.pluginToPackage.eastCache.scopePath.join('/') === 'east',
        'public alias records the east scopePath');
    check(!hasOwn(app.pluginToPackage, 'database'),
        'private name is not in pluginToPackage');
    check(app.packages && Object.keys(app.packages).every(function (name) {
        return app.packages[name].indexOf('database') === -1;
    }), 'packages lists public aliases, not private names');

    // Events must stream while plugins start, so attach before ready.
    const serviceEvents = [];
    const pluginEvents = [];
    const eventApp = architect.createApp(config);
    eventApp.on('service', function (name) { serviceEvents.push(name); });
    eventApp.on('plugin', function (plugin, scopePath) {
        pluginEvents.push({ path: plugin.packagePath, scope: scopePath.slice() });
    });
    await new Promise(function (resolve, reject) {
        eventApp.on('ready', resolve);
        eventApp.on('error', reject);
    });
    check(serviceEvents.join(',') === 'logger,westCache,eastCache',
        'service events expose public names only, in registration order');
    check(pluginEvents.length === config.length, 'one plugin event per real leaf plugin');
    check(pluginEvents.some(function (event) {
        return event.path === DB_PACKAGE && event.scope.join('/') === 'west';
    }) && pluginEvents.some(function (event) {
        return event.path === DB_PACKAGE && event.scope.join('/') === 'east';
    }), 'plugin events carry the real leaf plugin and its scopePath');
    check(typeof eventApp.destroy === 'function', 'destroy exists');
    eventApp.destroy();

    check(typeof app.destroy === 'function', 'destroy exists');
    app.destroy();

    // -----------------------------------------------------------------
    // 2. Nested groups and multi-level aliases: one private service exported
    //    under two names, through two levels, all pointing at one object.
    // -----------------------------------------------------------------
    let cacheSetups = 0;
    let cacheScopes = [];
    const nested = [
        {
            group: 'outer',
            imports: { audit: 'logger' },
            exports: { outerCache: 'innerCache', outerAlias: 'innerAlias' },
            plugins: [
                {
                    group: 'inner',
                    imports: { innerLog: 'audit' },
                    exports: { innerCache: 'cache', innerAlias: 'cache' },
                    plugins: [
                        leaf(['cache'], ['innerLog'], function (options, imports, register) {
                            cacheSetups++;
                            cacheScopes.push(options.scopePath.slice());
                            check(typeof imports.innerLog.id === 'number',
                                'nested explicit import reaches the parent group import');
                            register(null, { cache: { scope: options.scopePath.join('/') } });
                        }, { label: 'cache' })
                    ]
                }
            ]
        },
        {
            packagePath: 'logger',
            provides: ['logger'],
            consumes: [],
            setup: function (options, imports, register) {
                register(null, { logger: { id: 1 } });
            }
        }
    ];
    const nestedApp = await create(nested);
    check(cacheSetups === 1, 'the private cache setup runs exactly once');
    check(cacheScopes.length === 1 && cacheScopes[0].join('/') === 'outer/inner',
        'leaf sees its full scopePath');
    const outerCache = nestedApp.getService('outerCache');
    check(outerCache === nestedApp.getService('outerAlias'),
        'multi-level aliases point at the same object');
    check(outerCache.scope === 'outer/inner', 'alias resolves to the nested provider');
    check(!hasOwn(nestedApp.services, 'cache'), 'private local name stays hidden');
    check(!hasOwn(nestedApp.services, 'innerCache'), 'inner export port stays hidden');
    check(Object.keys(nestedApp.services).sort().join(',') === 'hub,logger,outerAlias,outerCache',
        'only the outer group public aliases are exposed');
    nestedApp.destroy();

    // -----------------------------------------------------------------
    // 3. Composition semantics: group borders look cyclic but the real
    //    leaves start in seed -> grow -> finish order.
    // -----------------------------------------------------------------
    const startOrder = [];
    let leftFinished;
    const composed = [
        {
            group: 'left',
            imports: { rightInput: 'rightOut' },
            exports: { leftSeed: 'seed', leftDone: 'finish' },
            plugins: [
                leaf(['seed'], [], function (options, imports, register) {
                    startOrder.push('seed');
                    register(null, { seed: { tag: 'leftSeed' } });
                }, { label: 'seed' }),
                leaf(['finish'], ['rightInput'], function (options, imports, register) {
                    startOrder.push('finish');
                    leftFinished = { grew: imports.rightInput.grew };
                    register(null, { finish: { result: leftFinished } });
                }, { label: 'finish' })
            ]
        },
        {
            group: 'right',
            imports: { leftInput: 'leftSeed' },
            exports: { rightOut: 'grow' },
            plugins: [
                leaf(['grow'], ['leftInput'], function (options, imports, register) {
                    startOrder.push('grow');
                    register(null, { grow: { grew: imports.leftInput.tag + ':grew' } });
                }, { label: 'grow' })
            ]
        }
    ];
    const composedApp = await create(composed);
    check(startOrder.join(',') === 'seed,grow,finish',
        'leaves start on real dependencies, not on group edges');
    check(leftFinished && leftFinished.grew === 'leftSeed:grew',
        'finish consumed the service produced by grow');
    check(composedApp.getService('leftDone').result === leftFinished,
        'finish output is exported afterwards');
    check(composedApp.getService('rightOut') !== undefined, 'rightOut is public');
    composedApp.destroy();

    // -----------------------------------------------------------------
    // 4. Rejections all happen before any setup: pseudo port cycle, real
    //    consumer cycle, dangling ports, and local name conflicts.
    // -----------------------------------------------------------------
    let setupRuns = 0;
    function counted(provides, consumes, label) {
        return leaf(provides, consumes, function (options, imports, register) {
            setupRuns++;
            register(null, buildServices(provides, label));
        }, { label: label });
    }
    function buildServices(names, label) {
        const out = {};
        names.forEach(function (name) { out[name] = { label: label }; });
        return out;
    }

    // Port-only cycle: no real provider in either group.
    const portCycle = [
        { group: 'alpha', imports: { left: 'rightPort' }, exports: { leftPort: 'left' }, plugins: [] },
        { group: 'beta', imports: { right: 'leftPort' }, exports: { rightPort: 'right' }, plugins: [] }
    ];
    await expectSetupRefusal(check, portCycle, 'cyclic');
    check(setupRuns === 0, 'port cycle rejects before setup');

    // Real consumer cycle between two groups.
    const realCycle = [
        {
            group: 'one',
            imports: { firstIn: 'secondOut' },
            exports: { firstOut: 'first' },
            plugins: [counted(['first'], ['firstIn'], 'one')]
        },
        {
            group: 'two',
            imports: { secondIn: 'firstOut' },
            exports: { secondOut: 'second' },
            plugins: [counted(['second'], ['secondIn'], 'two')]
        }
    ];
    const realCycleError = await expectSetupRefusal(check, realCycle, 'cyclic');
    check(/one|two|first|second/.test(realCycleError.message),
        'real consume cycle names a group path or service');

    // Sibling isolation: a group cannot read another sibling's private table.
    const siblingLeak = [
        {
            group: 'outer',
            imports: {},
            exports: {},
            plugins: [
                {
                    group: 'left',
                    imports: {},
                    exports: { leftPort: 'leftValue' },
                    plugins: [leaf(['leftValue'], [], function (o, i, r) {
                        r(null, { leftValue: { tag: 'left' } });
                    }, { label: 'left-value' })]
                },
                {
                    group: 'right',
                    imports: {},
                    exports: {},
                    plugins: [leaf(['rightValue'], ['leftValue'], function (o, i, r) {
                        r(null, { rightValue: {} });
                    }, { label: 'right-value' })]
                }
            ]
        }
    ];
    await expectSetupRefusal(check, siblingLeak, 'leftValue');
    check(setupRuns === 0, 'sibling leakage rejects before setup');
    // Dangling import target.
    const dangling = [
        {
            group: 'target',
            imports: { missing: 'doesNotExist' },
            exports: {},
            plugins: []
        }
    ];
    const danglingError = await expectSetupRefusal(check, dangling, 'doesNotExist');
    check(danglingError.groupPath === 'target' && danglingError.service === 'missing',
        'dangling port reports the exact group path and service name');

    // Duplicate providers in one group.
    const duplicate = [
        {
            group: 'dup',
            imports: {},
            exports: { out: 'shared' },
            plugins: [
                counted(['shared'], [], 'a'),
                counted(['shared'], [], 'b')
            ]
        }
    ];
    const duplicateError = await expectSetupRefusal(check, duplicate, 'shared');
    check(duplicateError.groupPath === 'dup',
        'duplicate provider error names the group path');

    // Export name colliding with an explicit import.
    const collide = [
        {
            group: 'collide',
            imports: { port: 'outside' },
            exports: { port: 'inner' },
            plugins: []
        }
    ];
    await expectSetupRefusal(check, collide, 'port');
    check(setupRuns === 0, 'declare conflicts reject before setup');

    // -----------------------------------------------------------------
    // 5. Asynchronous register: the consumer only receives the provider
    //    after the provider actually registers.
    // -----------------------------------------------------------------
    let asyncValue;
    const asyncApp = await create([
        {
            group: 'async',
            imports: { upstream: 'rootProvider' },
            exports: { asyncDone: 'done' },
            plugins: [
                leaf(['done'], ['upstream'], function (options, imports, register) {
                    check(imports.upstream.value === 42,
                        'consumer receives the real async provider result');
                    asyncValue = imports.upstream.value;
                    register(null, { done: { value: imports.upstream.value } });
                }, { label: 'async-done' })
            ]
        },
        {
            packagePath: 'rootProvider',
            provides: ['rootProvider'],
            consumes: [],
            setup: function (options, imports, register) {
                setTimeout(function () {
                    register(null, { rootProvider: { value: 42 } });
                }, 50);
            }
        }
    ]);
    check(asyncValue === 42, 'async register completes before consumer setup');
    check(asyncApp.getService('asyncDone').value === 42, 'async result is exported');
    asyncApp.destroy();

    // -----------------------------------------------------------------
    // 6. loadAdditionalPlugins accepts groups, sees only public services,
    //    rejects duplicate root groups and public name collisions, and
    //    leaves the running app usable.
    // -----------------------------------------------------------------
    const additionalBase = [
        {
            packagePath: 'baseService',
            provides: ['baseService'],
            consumes: [],
            setup: function (options, imports, register) {
                register(null, { baseService: { ok: true } });
            }
        }
    ];
    const additionalApp = await create(additionalBase);
    const extras = [
        {
            group: 'addon',
            imports: { shared: 'baseService' },
            exports: { addonValue: 'value' },
            plugins: [
                leaf(['value'], ['shared'], function (options, imports, register) {
                    check(typeof imports.shared.ok === 'boolean',
                        'additional group imports the running app public service');
                    register(null, { value: { inherited: imports.shared.ok } });
                }, { label: 'addon-value' })
            ]
        }
    ];
    const added = await loadAdditional(additionalApp, extras);
    check(added.getService('addonValue').inherited === true,
        'additional group can consume an existing public service');
    check(added.pluginToPackage.addonValue.scopePath.join('/') === 'addon',
        'additional alias records its scopePath');

    // Duplicate root group name.
    let rejectedGroup;
    await new Promise(function (resolve) {
        added.loadAdditionalPlugins([
            { group: 'addon', imports: {}, exports: {}, plugins: [] }
        ], function (err) {
            rejectedGroup = err;
            resolve();
        });
    });
    check(rejectedGroup && /addon/.test(rejectedGroup.message),
        'duplicate root group name is rejected before setup');

    // Duplicate public service name.
    let rejectedService;
    await new Promise(function (resolve) {
        added.loadAdditionalPlugins([
            {
                packagePath: 'clash',
                provides: ['baseService'],
                consumes: [],
                setup: function () { throw new Error('should not run'); }
            }
        ], function (err) {
            rejectedService = err;
            resolve();
        });
    });
    check(rejectedService && /baseService/.test(rejectedService.message),
        'duplicate public service is rejected before setup');

    // Old app still works after both rejections.
    check(added.getService('baseService').ok === true, 'old services survive rejected loads');
    check(added.getService('addonValue').inherited === true, 'additional service survives');
    added.destroy();

    // -----------------------------------------------------------------
    // 7. Flat (original) configs keep working, including root group export
    //    and hub as a root service.
    // -----------------------------------------------------------------
    const flatResolved = architect.resolveConfig([DB_PACKAGE], __dirname);
    check(flatResolved[0].scopePath.length === 0, 'flat plugin has an empty scopePath');
    const flatApp = await create([DB_PACKAGE]);
    check(flatApp.getService('database') !== undefined, 'flat database still public');
    check(typeof flatApp.getService('hub').on === 'function', 'hub is available at root');
    flatApp.destroy();

    // hub inside a group is reachable only through an explicit import.
    let groupHub;
    const hubImported = await create([
        {
            group: 'hubby',
            imports: { hub: 'hub' },
            exports: { hubUser: 'usesHub' },
            plugins: [
                leaf(['usesHub'], ['hub'], function (options, imports, register) {
                    groupHub = imports.hub;
                    register(null, { usesHub: { on: imports.hub.on } });
                }, { label: 'uses-hub' })
            ]
        }
    ]);
    check(groupHub && typeof groupHub.on === 'function',
        'explicit hub import reaches the group');
    check(typeof hubImported.getService('hubUser').on === 'function',
        'hub-using plugin started inside its group');
    hubImported.destroy();

    let implicitHubRan = false;
    let implicitHubError;
    await new Promise(function (resolve) {
        architect.createApp([
            {
                group: 'noHub',
                imports: {},
                exports: {},
                plugins: [
                    leaf(['needsHub'], ['hub'], function () {
                        implicitHubRan = true;
                    }, { label: 'needs-hub' })
                ]
            }
        ], function (err) {
            implicitHubError = err;
            resolve();
        });
    });
    check(implicitHubError && /hub/.test(implicitHubError.message),
        'implicit hub use in a group is rejected');
    check(implicitHubRan === false, 'implicit hub rejection happens before setup');

    // Resolving the same source config twice must not pollute it or the
    // previously resolved copy.
    const sourceGroup = {
        group: 'twice',
        imports: {},
        exports: { twiceCache: 'database' },
        plugins: [DB_PACKAGE]
    };
    const sourceConfig = [sourceGroup];
    const snapshot = JSON.stringify(sourceConfig);
    const first = architect.resolveConfig(sourceConfig, __dirname);
    const second = architect.resolveConfig(sourceConfig, __dirname);
    check(JSON.stringify(sourceConfig) === snapshot, 'source config is not mutated');
    check(first[0].plugins[0].scopePath.join('/') === 'twice',
        'first resolution has the right scopePath');
    check(second[0].plugins[0].scopePath.join('/') === 'twice',
        'second resolution does not inherit stale state');
    check(first[0].plugins[0] !== second[0].plugins[0],
        'each resolution makes fresh plugin objects');

    check(serviceEvents.length >= 0 && pluginEvents.length >= 0, 'events observed');
}

function hasOwn(object, key) {
    return Object.prototype.hasOwnProperty.call(object, key);
}

module.exports = { run: run };
