'use strict';
// Regression suite for composable group nodes in Architect.
// Exported entry point: async run(check), where check(condition, message)
// records one assertion.  Every app is built through the real public API:
// resolveConfig (sync and callback forms), createApp and loadAdditionalPlugins.
const ar = require('../architect');

const DB_PACKAGE = './demos/calculator/plugins/db';

function create(config) {
    return new Promise((ok, no) =>
        ar.createApp(config, (err, app) => err ? no(err) : ok(app)));
}

function resolveAsync(config, base) {
    return new Promise((ok, no) =>
        ar.resolveConfig(config, base, (err, resolved) => err ? no(err) : ok(resolved)));
}

function expectCreateError(config) {
    return new Promise(ok => ar.createApp(config, err => ok(err)));
}

function expectLoadError(app, config) {
    return new Promise(ok => app.loadAdditionalPlugins(config, err => ok(err)));
}

// Inline leaf plugin.  Local service names are intentionally reused across
// groups to prove plugin authors never have to rename anything.
function leaf(name, provides, consumes, options) {
    options = options || {};
    return {
        packagePath: 'plugins/' + name,
        provides: provides.slice(),
        consumes: consumes.slice(),
        setup: function setup(opts, imports, register) {
            const seen = options.seen || (options.seen = []);
            seen.push({
                name: name,
                scopePath: opts.scopePath.slice(),
                importKeys: Object.keys(imports).sort(),
                imports: imports
            });
            const provided = {};
            provides.forEach(function (svc) {
                provided[svc] = { service: svc, owner: name, scopePath: opts.scopePath.slice() };
            });
            if (options.onDestroy) provided.onDestroy = options.onDestroy;
            if (options.async) {
                return setTimeout(function () { register(null, provided); }, options.delay || 15);
            }
            register(null, provided);
        }
    };
}

async function run(check) {
    const base = process.cwd();

    // ------------------------------------------------------------------
    // 1. Both resolveConfig forms understand groups, stamp scopePath, keep
    //    the original packagePath and never pollute the caller's objects.
    // ------------------------------------------------------------------
    const rawTree = [
        { group: 'west', exports: { westDb: 'database' },
          plugins: [{ packagePath: DB_PACKAGE }] },
        { group: 'east', exports: { eastDb: 'database' },
          plugins: [{ packagePath: DB_PACKAGE }] }
    ];
    const syncResolved = ar.resolveConfig(rawTree, base);
    const asyncResolved = await resolveAsync(rawTree, base);

    check(Array.isArray(syncResolved[0].plugins) && syncResolved[0].plugins.length === 1,
        'sync resolve expands group leaves');
    check(typeof syncResolved[0].plugins[0].setup === 'function',
        'sync resolve loads the package setup');
    check(syncResolved[0].plugins[0].setup === asyncResolved[0].plugins[0].setup,
        'sync and callback resolution load the same module');
    check(Array.isArray(syncResolved[0].plugins[0].scopePath) &&
        syncResolved[0].plugins[0].scopePath.join('.') === 'west',
        'west leaf gets scopePath ["west"]');
    check(asyncResolved[1].plugins[0].scopePath.join('.') === 'east',
        'east leaf gets scopePath ["east"]');
    check(/demos\/calculator\/plugins\/db$/.test(syncResolved[0].plugins[0].packagePath),
        'resolved packagePath is the real module path, not a rewritten alias');
    check(/demos\/calculator\/plugins\/db$/.test(asyncResolved[1].plugins[0].packagePath),
        'async resolved packagePath is the real module path');
    check(rawTree[0].plugins[0].setup === undefined,
        'raw config object is not mutated with setup');
    check(rawTree[0].plugins[0].scopePath === undefined,
        'raw config object is not polluted with scopePath');
    check(rawTree[0].plugins[0].packagePath === DB_PACKAGE,
        'raw packagePath is left untouched');

    // ------------------------------------------------------------------
    // 2. Two instances of the same package: independent stores, private
    //    names hidden, public surface only, aliases share one object.
    // ------------------------------------------------------------------
    const twoStores = ar.resolveConfig([
        { group: 'west', exports: { westDb: 'database', westDbMirror: 'database' },
          plugins: [{ packagePath: DB_PACKAGE }] },
        { group: 'east', exports: { eastDb: 'database' },
          plugins: [{ packagePath: DB_PACKAGE }] }
    ], base);
    const app = ar.createApp(twoStores);
    const serviceEvents = [];
    const pluginEvents = [];
    app.on('service', function (name) { serviceEvents.push(name); });
    app.on('plugin', function (plugin) { pluginEvents.push(plugin.scopePath.slice()); });
    await new Promise(function (ok, no) {
        app.once('ready', ok);
        app.once('error', no);
    });

    check(typeof app.getService('westDb').put === 'function',
        'west public store is reachable by its port name');
    check(typeof app.getService('eastDb').put === 'function',
        'east public store is reachable by its port name');
    check(app.services.database === undefined,
        'private local service name "database" is not exposed on app.services');
    let getServiceThrew = false;
    try { app.getService('database'); } catch (e) { getServiceThrew = true; }
    check(getServiceThrew, 'getService rejects the private local name');
    check(serviceEvents.indexOf('database') === -1,
        'service events never carry the private name');
    check(serviceEvents.slice().sort().join(',') === 'eastDb,westDb,westDbMirror',
        'service events carry only root public names (incl. both aliases)');
    check(app.getService('westDb') === app.getService('westDbMirror'),
        'two export aliases of one service are the same object');
    check(app.getService('westDb') !== app.getService('eastDb'),
        'the two same-package instances are distinct objects');

    app.getService('westDb').put('record', { region: 'west', n: 1 }, function () {});
    app.getService('eastDb').put('record', { region: 'east', n: 2 }, function () {});
    const westRecord = await new Promise(ok => app.getService('westDb').get('record', ok));
    const eastRecord = await new Promise(ok => app.getService('eastDb').get('record', ok));
    check(westRecord.region === 'west' && westRecord.n === 1, 'west store keeps its own record');
    check(eastRecord.region === 'east' && eastRecord.n === 2, 'east store keeps its own record');

    check(Array.isArray(app.pluginToPackage.westDb.scopePath) &&
        app.pluginToPackage.westDb.scopePath.join('.') === 'west',
        'pluginToPackage records the provider scopePath');
    check(app.pluginToPackage.westDb.path === app.pluginToPackage.westDbMirror.path,
        'both aliases point at the actual provider package');
    check(app.pluginToPackage.database === undefined,
        'pluginToPackage contains no private name');
    const packageServiceNames = Object.keys(app.packages).reduce(function (all, pkg) {
        return all.concat(app.packages[pkg]);
    }, []);
    check(packageServiceNames.indexOf('database') === -1,
        'packages lists only public aliases, never private names');
    check(pluginEvents.length === 2 &&
        pluginEvents[0].join('.') === 'west' && pluginEvents[1].join('.') === 'east',
        'plugin events target real leaf plugins and carry scopePath');

    // Re-instantiating the same resolved config must produce a fresh app.
    const secondApp = await create(twoStores);
    check(secondApp.getService('westDb') !== app.getService('westDb'),
        'a second createApp run builds independent instances from the same config');

    // ------------------------------------------------------------------
    // 3. Nested group with multi-level ports and several aliases, all
    //    resolving to the single leaf object with one setup execution.
    // ------------------------------------------------------------------
    const nestedSeen = [];
    const nestedApp = await create([
        {
            group: 'outer',
            exports: { rootA: 'mid', rootB: 'mid' },
            plugins: [
                {
                    group: 'inner',
                    exports: { mid: 'leafSvc' },
                    plugins: [leaf('deep', ['leafSvc'], [], { seen: nestedSeen })]
                }
            ]
        }
    ]);
    check(nestedSeen.length === 1 && nestedSeen[0].scopePath.join('.') === 'outer.inner',
        'nested leaf setup runs once with the full root-to-leaf scopePath');
    check(nestedApp.getService('rootA') === nestedApp.getService('rootB'),
        'multi-level aliases share the same object');
    check(nestedApp.pluginToPackage.rootA.scopePath.join('.') === 'outer.inner',
        'alias metadata keeps the nested scopePath');
    check(nestedApp.services.leafSvc === undefined && nestedApp.services.mid === undefined,
        'intermediate and leaf private names stay hidden');

    // ------------------------------------------------------------------
    // 4. Group-level pseudo-cycle: leftSeed/rightOut look mutually
    //    dependent across group boundaries, but real leaf edges order
    //    seed -> grow -> finish, and leftDone is exported afterwards.
    // ------------------------------------------------------------------
    const order = [];
    const ordered = name => ({
        packagePath: 'plugins/' + name,
        provides: [name + 'Svc'],
        consumes: name === 'finish' ? ['rightInput']
            : name === 'grow' ? ['leftInput'] : [],
        setup: function (opts, imports, register) {
            order.push(name);
            const out = {};
            out[name + 'Svc'] = { by: name, imports: Object.keys(imports) };
            register(null, out);
        }
    });
    const pseudoApp = await create([
        {
            group: 'left',
            imports: { rightInput: 'rightOut' },
            exports: { leftSeed: 'seedSvc', leftDone: 'finishSvc' },
            plugins: [ordered('seed'), ordered('finish')]
        },
        {
            group: 'right',
            imports: { leftInput: 'leftSeed' },
            exports: { rightOut: 'growSvc' },
            plugins: [ordered('grow')]
        }
    ]);
    check(order.join(',') === 'seed,grow,finish',
        'startup follows real leaf dependencies, not a fictional group cycle');
    check(pseudoApp.getService('leftSeed') && pseudoApp.getService('rightOut') &&
        pseudoApp.getService('leftDone'),
        'all boundary ports including the later leftDone are exported');

    // A group declared later can be referenced by an earlier group.
    const forwardApp = await create([
        { group: 'first', imports: { need: 'laterOut' }, exports: { firstOut: 'rSvc' },
          plugins: [leaf('r', ['rSvc'], ['need'])] },
        { group: 'second', exports: { laterOut: 'pSvc' },
          plugins: [leaf('p', ['pSvc'], [])] }
    ]);
    check(forwardApp.getService('firstOut') && forwardApp.getService('laterOut'),
        'later-declared groups can be imported by earlier groups');

    // ------------------------------------------------------------------
    // 5. Asynchronous register: a consumer waits for the provider's
    //    delayed object and receives exactly that object.
    // ------------------------------------------------------------------
    const asyncSeen = [];
    let asyncProviderObject;
    const asyncApp = await create([
        {
            group: 'asynczone',
            exports: { pubProvider: 'providerSvc', pubConsumer: 'consumerSvc' },
            plugins: [
                leaf('slowProvider', ['providerSvc'], [], { seen: asyncSeen, async: true, delay: 25 }),
                {
                    packagePath: 'plugins/asyncConsumer',
                    provides: ['consumerSvc'],
                    consumes: ['providerSvc'],
                    setup: function (opts, imports, register) {
                        asyncSeen.push({ name: 'asyncConsumer', got: imports.providerSvc });
                        register(null, { consumerSvc: { echo: function () { return imports.providerSvc; } } });
                    }
                }
            ]
        }
    ]);
    check(asyncSeen[0].name === 'slowProvider' && asyncSeen[1].name === 'asyncConsumer',
        'async provider finishes setup before the consumer starts');
    asyncProviderObject = asyncApp.getService('pubProvider');
    check(asyncApp.getService('pubConsumer').echo() === asyncProviderObject,
        'consumer receives the completed async-registered object');

    // hub is only available inside a group through an explicit import.
    let capturedHub;
    const hubApp = ar.createApp([
        { group: 'hubzone', imports: { log: 'hub' }, exports: { hubSvc: 'sSvc' },
          plugins: [{
              packagePath: 'plugins/hubuser', provides: ['sSvc'], consumes: ['log'],
              setup: function (opts, imports, register) {
                  capturedHub = imports.log;
                  register(null, { sSvc: {} });
              }
          }] }
    ]);
    await new Promise(function (ok, no) { hubApp.once('ready', ok); hubApp.once('error', no); });
    check(capturedHub === hubApp.services.hub, 'explicit hub import delivers the root hub');

    // ------------------------------------------------------------------
    // 6. All failure modes are rejected before any setup runs, with the
    //    concrete group path and service name in the message.
    // ------------------------------------------------------------------
    let setupCount = 0;
    const counting = name => ({
        packagePath: 'plugins/' + name, provides: [name], consumes: [],
        setup: function (o, i, register) { setupCount++; register(null, (function () {
            const out = {}; out[name] = {}; return out;
        })()); }
    });

    // 6a. Alias-only forwarding loop with no real provider.
    let err = await expectCreateError([
        { group: 'a', imports: { x: 'yOut' }, exports: { xOut: 'x' }, plugins: [] },
        { group: 'b', imports: { y: 'xOut' }, exports: { yOut: 'y' }, plugins: [] }
    ]);
    check(err instanceof Error && /cycle/i.test(err.message),
        'alias-only forwarding loop is reported as a cycle');
    check(/a/.test(err.message) && /b/.test(err.message) && /xOut/.test(err.message),
        'alias cycle error names the group hops and ports instead of chasing forever');

    // 6b. Real leaf consumption cycle.
    err = await expectCreateError([
        { group: 'cyc', exports: { aPub: 'a', bPub: 'b' }, plugins: [
            { packagePath: 'plugins/pa', provides: ['a'], consumes: ['b'],
              setup: function (o, i, r) { setupCount++; r(null, { a: {} }); } },
            { packagePath: 'plugins/pb', provides: ['b'], consumes: ['a'],
              setup: function (o, i, r) { setupCount++; r(null, { b: {} }); } }
        ] }
    ]);
    check(err instanceof Error && /cyclic/i.test(err.message),
        'real leaf consumption cycle is rejected');
    check(/group 'cyc'/.test(err.message) && /'a'/.test(err.message) && /'b'/.test(err.message),
        'real cycle error names the group path and the conflicting services');

    // 6c. A port that points at nothing.
    err = await expectCreateError([
        { group: 'lost', imports: { in: 'ghost' }, exports: { out: 'svc' },
          plugins: [leaf('svc', ['svc'], ['in'])] }
    ]);
    check(err instanceof Error && /group 'lost'/.test(err.message) && /'ghost'/.test(err.message),
        'missing import target reports group path and service name');
    err = await expectCreateError([
        { group: 'lost2', exports: { out: 'nowhere' }, plugins: [counting('z')] }
    ]);
    check(err instanceof Error && /group 'lost2'/.test(err.message) && /'nowhere'/.test(err.message),
        'missing export target reports group path and service name');

    // 6d. Local name conflicts between provider, export port and import.
    err = await expectCreateError([
        { group: 'clash', imports: { svc: 'hub' }, exports: { out: 'svc' },
          plugins: [leaf('clasher', ['svc'], [])] }
    ]);
    check(err instanceof Error && /Duplicate service name 'svc'/.test(err.message) &&
        /group 'clash'/.test(err.message),
        'provider/import collision is rejected with group path and service name');
    err = await expectCreateError([
        { group: 'clash2a', exports: { dup: 'a' }, plugins: [leaf('a', ['a'], [])] },
        { group: 'clash2b', exports: { dup: 'b' }, plugins: [leaf('b', ['b'], [])] }
    ]);
    check(err instanceof Error && /Duplicate service name 'dup'/.test(err.message) &&
        /group '<root>'/.test(err.message),
        'two groups exporting the same parent port name are rejected');

    // 6e. Invalid group identifiers.
    err = await expectCreateError([ { group: '1west', plugins: [] } ]);
    check(err instanceof Error && /Invalid group name '1west'/.test(err.message),
        'group names must start with a letter');
    err = await expectCreateError([ { group: 'bad name', plugins: [] } ]);
    check(err instanceof Error && /Invalid group name 'bad name'/.test(err.message),
        'group names reject spaces');

    check(setupCount === 0, 'no setup executes while any validation error is pending');

    // A group cannot read parent, sibling or other-group private tables.
    err = await expectCreateError([
        { group: 'owner', exports: { pub: 'pSvc' }, plugins: [leaf('p', ['pSvc'], [])] },
        { group: 'spy', imports: { stolen: 'pSvc' }, exports: { spyOut: 'sSvc' },
          plugins: [leaf('s', ['sSvc'], ['stolen'])] }
    ]);
    check(err instanceof Error && /'pSvc'/.test(err.message),
        'a sibling group cannot import another group\'s private local service');

    // A nested group cannot see the root directly: the parent must relay hub.
    err = await expectCreateError([
        { group: 'outer', exports: { oPub: 'innerSvc' }, plugins: [
            { group: 'inner', imports: { log: 'hub' }, exports: { innerSvc: 'nSvc' },
              plugins: [leaf('nested', ['nSvc'], ['log'])] }
        ] }
    ]);
    check(err instanceof Error && /group 'outer > inner'/.test(err.message) && /'hub'/.test(err.message),
        'a nested group cannot import a root service without an explicit parent relay');

    // The same topology succeeds when the outer group explicitly relays hub.
    let nestedGotHub;
    const relayApp = await create([
        { group: 'outer', imports: { outerHub: 'hub' }, exports: { oPub: 'innerSvc' },
          plugins: [
              { group: 'inner', imports: { log: 'outerHub' }, exports: { innerSvc: 'nSvc' },
                plugins: [{
                    packagePath: 'plugins/nestedHubUser', provides: ['nSvc'], consumes: ['log'],
                    setup: function (opts, imports, register) {
                        nestedGotHub = imports.log;
                        register(null, { nSvc: { scopePath: opts.scopePath.slice() } });
                    }
                }] }
          ] }
    ]);
    check(nestedGotHub === relayApp.services.hub,
        'a relayed import delivers the root hub through every group boundary');
    check(relayApp.getService('oPub').scopePath.join('.') === 'outer.inner',
        'relayed nested service exports with the full scope path');

    // ------------------------------------------------------------------
    // 7. loadAdditionalPlugins accepts groups with the same boundary rules.
    // ------------------------------------------------------------------
    const additionalSeen = [];
    await new Promise(function (ok, no) {
        app.loadAdditionalPlugins([
            { group: 'extra', imports: { feed: 'westDb' }, exports: { extraView: 'viewSvc' },
              plugins: [leaf('view', ['viewSvc'], ['feed'], { seen: additionalSeen, async: true })] }
        ], function (loadErr) { loadErr ? no(loadErr) : ok(); });
    });
    check(additionalSeen.length === 1 && additionalSeen[0].scopePath.join('.') === 'extra',
        'additional group leaf runs with its own scopePath');
    check(additionalSeen[0].importKeys.join(',') === 'feed',
        'additional plugin receives imports under its local name');
    check(app.getService('extraView') && app.services.feed === undefined &&
        app.services.viewSvc === undefined,
        'additional group exposes only the root port and hides private names');

    // The new group may use an already-public service but not old privates.
    err = await expectLoadError(app, [
        { group: 'intruder', imports: { stolen: 'database' }, exports: { iOut: 'iSvc' },
          plugins: [leaf('i', ['iSvc'], ['stolen'])] }
    ]);
    check(err instanceof Error && /group 'intruder'/.test(err.message) && /'database'/.test(err.message),
        'additional groups cannot reach the old group\'s private services');
    check(app.getService('westDb') && app.getService('extraView'),
        'the original app stays usable after a rejected additional load');
    check(app.services.database === undefined && app.services.iSvc === undefined,
        'a rejected additional load leaks no private or half-created services');

    err = await expectLoadError(app, [ { group: 'west', plugins: [] } ]);
    check(err instanceof Error && /Duplicate root group name 'west'/.test(err.message),
        'duplicate root group name in additional config is rejected');

    err = await expectLoadError(app, [
        { group: 'again', exports: { westDb: 'xSvc' }, plugins: [leaf('x', ['xSvc'], [])] }
    ]);
    check(err instanceof Error && /Duplicate service name 'westDb'/.test(err.message),
        'additional public service colliding with an existing one is rejected');
    check(app.getService('westDb').put && app.getService('eastDb'),
        'original services remain intact after collision rejection');

    // A collision is also rejected while the first load is still in flight
    // (before "ready"), and the rejected load never starts its setup.
    const racingApp = ar.createApp([
        { group: 'racebase', exports: { raceBase: 'rbSvc' },
          plugins: [leaf('rb', ['rbSvc'], [], { async: true, delay: 30 })] }
    ]);
    const racingReady = new Promise(function (ok, no) {
        racingApp.once('ready', ok);
        racingApp.once('error', no);
    });
    const loadNow = cfg => new Promise(ok => racingApp.loadAdditionalPlugins(cfg, err => ok(err)));
    const colliding = await Promise.all([
        loadNow([{ group: 'winner', exports: { racePub: 'wSvc' },
            plugins: [leaf('w', ['wSvc'], [])] }]),
        loadNow([{ group: 'loser', exports: { racePub: 'lSvc' },
            plugins: [leaf('l', ['lSvc'], [])] }])
    ]);
    const raceErrors = colliding.filter(Boolean);
    check(raceErrors.length === 1 && /Duplicate service name 'racePub'/.test(raceErrors[0].message),
        'one of two concurrent same-name additional loads is rejected before setup');
    await racingReady;
    check(racingApp.getService('raceBase') && racingApp.getService('racePub'),
        'the accepted in-flight load still reaches ready and publishes its port');

    // ------------------------------------------------------------------
    // 8. Existing flat configs and the onDestroy interface still work.
    // ------------------------------------------------------------------
    const destroyed = [];
    const flatConfig = ar.resolveConfig([
        { packagePath: DB_PACKAGE },
        {
            packagePath: 'plugins/flatConsumer', provides: ['report'], consumes: ['database'],
            setup: function (opts, imports, register) {
                check(Array.isArray(opts.scopePath) && opts.scopePath.length === 0,
                    'root-level leaf plugin gets an empty scopePath');
                check(imports.database && typeof imports.database.get === 'function',
                    'flat config plugins still consume by their original service name');
                register(null, {
                    report: { read: key => new Promise(done => imports.database.get(key, done)) },
                    onDestroy: function () { destroyed.push('flatConsumer'); }
                });
            }
        }
    ], base);
    const flatApp = await create(flatConfig);
    flatApp.getService('database').put('flat', { ok: true }, function () {});
    const flatRecord = await flatApp.getService('report').read('flat');
    check(flatRecord.ok === true, 'flat configuration keeps working unchanged');
    flatApp.destroy();
    check(destroyed.join(',') === 'flatConsumer', 'onDestroy hooks still run through destroy()');

    const groupedDestroyed = [];
    const destroyApp = await create([
        { group: 'destructible', exports: { d: 'dSvc' },
          plugins: [leaf('d', ['dSvc'], [], { onDestroy: function () {
              groupedDestroyed.push('d');
          } })] }
    ]);
    destroyApp.destroy();
    check(groupedDestroyed.join(',') === 'd', 'grouped leaf onDestroy hooks run');
}

module.exports = { run: run };
