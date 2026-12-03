/*
 * Plugin lifecycle tests for the Phosphor workbench.
 *
 * Loaded by `node task_support/run.cjs target` inside the non-rendering
 * DOM shell. Uses the real Application, Token and CommandRegistry from
 * the offline bundle. All asynchrony is driven by manually resolved
 * promises; there are no sleeps or timers.
 */

/**
 * Create a manually controlled deferred promise.
 */
function deferred() {
  let resolve;
  let reject;
  const promise = new Promise((res, rej) => {
    resolve = res;
    reject = rej;
  });
  return { promise, resolve, reject };
}

/**
 * Run `fn` and return the thrown error, or `null` if it did not throw.
 */
function captureThrow(fn) {
  try {
    fn();
    return null;
  } catch (error) {
    return error;
  }
}

/**
 * Subscribe to commandChanged and record `{id, type}` events.
 */
function trackChanges(app) {
  const events = [];
  app.commands.commandChanged.connect((_sender, args) => {
    events.push({ id: args.id, type: args.type });
  });
  return events;
}

/**
 * Build a real application with a non-rendering shell widget.
 */
function makeApp(P) {
  return new P.Application({ shell: new P.Widget() });
}

async function runPluginTests(P, check) {
  // -----------------------------------------------------------------------
  // owned_layers: stacked contributions, single-layer disposal, signals.
  // -----------------------------------------------------------------------
  await check.group('owned_layers', async () => {
    const app = makeApp(P);
    check.ok(app.commands instanceof P.CommandRegistry);
    const events = trackChanges(app);

    // The direct registration is the single bottom contribution.
    const builtinHandle = app.commands.addCommand('format', {
      label: 'Builtin',
      caption: 'Builtin caption',
      mnemonic: 0,
      isEnabled: () => true,
      isVisible: () => true,
      execute: args => 'builtin:' + (args && args.value != null ? args.value : 0)
    });
    check.equal(app.commands.hasCommand('format'), true);
    check.equal(app.commands.label('format'), 'Builtin');
    check.equal(app.commands.caption('format'), 'Builtin caption');
    check.equal(app.commands.mnemonic('format'), 0);
    check.equal(app.commands.isEnabled('format'), true);
    check.equal(app.commands.isVisible('format'), true);
    check.equal(await app.commands.execute('format', { value: 41 }), 'builtin:41');
    check.deepEqual(events.filter(e => e.id === 'format').map(e => e.type), ['added']);

    // Direct addCommand keeps the original duplicate error while any
    // live contribution (including plugin overlays) exists.
    const duplicate = captureThrow(() => app.commands.addCommand('format', {
      execute: () => 'duplicate'
    }));
    check.ok(duplicate && duplicate.message.includes('already registered'));

    // Scopes are gated: unknown and registered-but-dormant plugins fail.
    check.ok(captureThrow(() => app.commandScope('missing')) instanceof Error);
    app.registerPlugin({ id: 'dormant', activate: () => undefined });
    check.ok(captureThrow(() => app.commandScope('dormant')) instanceof Error);

    // Concurrent activatePlugin calls keep merging onto one activation.
    let mergeCalls = 0;
    app.registerPlugin({
      id: 'merged',
      activate: () => { mergeCalls++; }
    });
    await Promise.all([
      app.activatePlugin('merged'),
      app.activatePlugin('merged')
    ]);
    check.equal(mergeCalls, 1);

    const handles = {};

    // First plugin overlay on top of the direct bottom layer.
    app.registerPlugin({
      id: 'core',
      activate: pluginApp => {
        const scope = pluginApp.commandScope('core');
        handles.core = scope.addCommand('format', {
          label: 'Core',
          caption: 'Core caption',
          isEnabled: () => true,
          execute: () => 'core'
        });
        handles.coreOnly = scope.addCommand('core-only', {
          label: 'Core only',
          execute: () => 'core-only'
        });
      }
    });
    await app.activatePlugin('core');
    check.equal(app.commands.label('format'), 'Core');
    // Repeated lookups within the same activation generation return the
    // same stable scope handle.
    check.ok(app.commandScope('core') === app.commandScope('core'));
    check.equal(app.commands.caption('format'), 'Core caption');
    check.equal(await app.commands.execute('format'), 'core');
    check.equal(app.commands.label('core-only'), 'Core only');
    check.equal(await app.commands.execute('core-only'), 'core-only');

    // Second overlay.
    app.registerPlugin({
      id: 'formatter',
      activate: pluginApp => {
        const scope = pluginApp.commandScope('formatter');
        handles.formatter = scope.addCommand('format', {
          label: 'Formatter',
          caption: 'Formatter caption',
          isEnabled: () => true,
          execute: () => 'formatter'
        });
      }
    });
    await app.activatePlugin('formatter');
    check.equal(app.commands.label('format'), 'Formatter');
    check.equal(await app.commands.execute('format'), 'formatter');

    // An async activation keeps using the same scope across an await.
    const previewEntered = deferred();
    const previewGate = deferred();
    let previewScope = null;
    app.registerPlugin({
      id: 'preview',
      activate: async pluginApp => {
        const scope = pluginApp.commandScope('preview');
        previewScope = scope;
        handles.previewFirst = scope.addCommand('format', {
          label: 'Preview first',
          caption: 'Preview first caption',
          execute: () => 'preview-first'
        });
        previewEntered.resolve();
        await previewGate.promise;
        // The same scope object (same activation generation) is used after
        // the await; no global "current plugin" is involved.
        handles.preview = scope.addCommand('format', {
          label: 'Preview',
          caption: 'Preview caption',
          isEnabled: () => false,
          isToggled: () => true,
          execute: () => 'preview'
        });
      }
    });
    const previewActivation = app.activatePlugin('preview');
    await previewEntered.promise;
    check.equal(app.commands.label('format'), 'Preview first');
    check.ok(previewScope && typeof previewScope.addCommand === 'function');
    previewGate.resolve();
    await previewActivation;
    check.equal(app.commands.label('format'), 'Preview');
    check.equal(app.commands.caption('format'), 'Preview caption');
    check.equal(app.commands.isEnabled('format'), false);
    check.equal(app.commands.isToggled('format'), true);
    check.equal(await app.commands.execute('format'), 'preview');

    // Every query/execution entry reads the same top layer.
    check.equal(app.commands.iconClass('format'), '');
    check.deepEqual(app.commands.dataset('format'), {});

    check.deepEqual(
      events.filter(e => e.id === 'format').map(e => e.type),
      ['added', 'changed', 'changed', 'changed', 'changed']
    );

    // A listener observes the committed visible state at emit time.
    const observedLabels = [];
    app.commands.commandChanged.connect((_sender, args) => {
      if (args.id === 'format') {
        observedLabels.push(app.commands.label('format'));
      }
    });

    const eventCountBeforeRemovals = events.length;

    // Remove a hidden middle layer (formatter) and a hidden layer beneath
    // the top (previewFirst): neither changes the visible command and
    // neither emits.
    handles.formatter.dispose();
    handles.formatter.dispose(); // duplicate dispose is a no-op
    check.equal(handles.formatter.isDisposed, true);
    handles.previewFirst.dispose();
    check.equal(events.length, eventCountBeforeRemovals);
    check.equal(app.commands.label('format'), 'Preview');
    check.equal(await app.commands.execute('format'), 'preview');

    // Remove the top preview layer: the surviving core layer becomes
    // current. Disposed hidden layers must not resurrect.
    handles.preview.dispose();
    check.equal(events.length, eventCountBeforeRemovals + 1);
    check.deepEqual(events.slice(-1), [{ id: 'format', type: 'changed' }]);
    check.equal(app.commands.label('format'), 'Core');
    check.equal(await app.commands.execute('format'), 'core');
    check.deepEqual(observedLabels, ['Core']);

    // Remove the core layer: the direct builtin bottom is restored.
    handles.core.dispose();
    check.deepEqual(events.slice(-1), [{ id: 'format', type: 'changed' }]);
    check.equal(app.commands.label('format'), 'Builtin');
    check.equal(await app.commands.execute('format', { value: 2 }), 'builtin:2');
    check.deepEqual(observedLabels, ['Core', 'Builtin']);
    // The separate core-only contribution has its own disposable and
    // survives removal of core's format layer.
    check.equal(await app.commands.execute('core-only'), 'core-only');
    handles.coreOnly.dispose();

    // Remove the last layer: the command disappears with one 'removed'.
    builtinHandle.dispose();
    check.deepEqual(events.slice(-1), [{ id: 'format', type: 'removed' }]);
    check.equal(app.commands.hasCommand('format'), false);
    check.equal(app.commands.label('format'), '');
    check.equal(app.commands.isEnabled('format'), false);
    await check.rejects(() => app.commands.execute('format'),
      error => error.message.includes('not registered'));
    check.deepEqual(observedLabels, ['Core', 'Builtin', '']);

    // Repeated disposal of every handle adds no events.
    const finalCount = events.length;
    builtinHandle.dispose();
    handles.core.dispose();
    handles.formatter.dispose();
    handles.preview.dispose();
    handles.previewFirst.dispose();
    handles.coreOnly.dispose();
    check.equal(events.length, finalCount);
    check.deepEqual(events.filter(e => e.id === 'format').map(e => e.type),
      ['added', 'changed', 'changed', 'changed', 'changed',
       'changed', 'changed', 'removed']);
  });

  // -----------------------------------------------------------------------
  // activation_failure: rollback of the failed attempt's own layers,
  // interleaved successful plugins, scope invalidation and retry.
  // -----------------------------------------------------------------------
  await check.group('activation_failure', async () => {
    const app = makeApp(P);
    const events = trackChanges(app);
    app.commands.addCommand('format', {
      label: 'Builtin',
      execute: () => 'builtin'
    });

    const failError = new Error('activation stopped');
    const gate = deferred();
    const entered = deferred();
    let attempts = 0;
    let firstScope = null;

    app.registerPlugin({
      id: 'alpha',
      activate: async pluginApp => {
        attempts++;
        const scope = pluginApp.commandScope('alpha');
        if (attempts === 1) {
          firstScope = scope;
          scope.addCommand('format', { label: 'Alpha1', execute: () => 'alpha1' });
          entered.resolve();
          await gate.promise;
          // Same scope across the await, adding another own layer.
          scope.addCommand('format', { label: 'Alpha2', execute: () => 'alpha2' });
          throw failError;
        }
        scope.addCommand('format', {
          label: 'AlphaRetry',
          caption: 'Retry caption',
          execute: () => 'alpha-retry'
        });
        return { alpha: true };
      }
    });

    const alphaPromise = app.activatePlugin('alpha');
    // Guard against any unhandled rejection before the test observes it.
    alphaPromise.catch(() => undefined);
    await entered.promise;
    check.equal(app.commands.label('format'), 'Alpha1');

    // While activation is pending the plugin is eligible for a scope.
    check.ok(firstScope && typeof firstScope.addCommand === 'function');

    // Interleave a successful plugin whose overlay lands above alpha's
    // pending first layer.
    app.registerPlugin({
      id: 'beta',
      activate: pluginApp => {
        const scope = pluginApp.commandScope('beta');
        scope.addCommand('format', { label: 'Beta', execute: () => 'beta' });
        scope.addCommand('beta-only', { label: 'Beta only', execute: () => 'beta-only' });
      }
    });
    await app.activatePlugin('beta');
    check.equal(app.commands.label('format'), 'Beta');
    check.equal(await app.commands.execute('format'), 'beta');

    // A successfully activated service provider stays available even when
    // a consuming plugin fails to activate.
    const baseToken = new P.Token('base-service');
    const baseService = { name: 'base' };
    let baseActivations = 0;
    app.registerPlugin({
      id: 'base',
      provides: baseToken,
      activate: () => {
        baseActivations++;
        return baseService;
      }
    });
    await app.activatePlugin('base');

    const consumerError = new Error('consumer boom');
    app.registerPlugin({
      id: 'bad-consumer',
      requires: [baseToken],
      activate: (_pluginApp, base) => {
        check.ok(base === baseService);
        throw consumerError;
      }
    });
    await check.rejects(
      () => app.activatePlugin('bad-consumer'),
      error => error === consumerError
    );
    check.equal(baseActivations, 1);
    check.ok(await app.resolveRequiredService(baseToken) === baseService);

    // Let alpha's first attempt fail. Its two layers are revoked in
    // registration order; the hidden Alpha1 removal is silent and the
    // top Alpha2 removal restores the interleaved Beta layer.
    gate.resolve();
    await check.rejects(() => alphaPromise, error => error === failError);
    check.equal(attempts, 1);
    check.equal(app.commands.label('format'), 'Beta');
    check.equal(await app.commands.execute('format'), 'beta');
    check.equal(app.commands.label('beta-only'), 'Beta only');
    check.equal(await app.commands.execute('beta-only'), 'beta-only');

    // The failed attempt's scope and a freshly requested scope are dead.
    check.ok(captureThrow(() => firstScope.addCommand('late', { execute: () => 1 })) instanceof Error);
    check.ok(captureThrow(() => app.commandScope('alpha')) instanceof Error);

    // Signal history for format: added(builtin), Alpha1, Beta, Alpha2
    // adds, then one changed when the top failed layer is rolled back.
    check.deepEqual(
      events.filter(e => e.id === 'format').map(e => e.type),
      ['added', 'changed', 'changed', 'changed', 'changed']
    );
    check.deepEqual(
      events.filter(e => e.id === 'beta-only').map(e => e.type),
      ['added']
    );

    // Retry succeeds: a new generation and scope are issued.
    await app.activatePlugin('alpha');
    check.equal(attempts, 2);
    check.equal(app.commands.label('format'), 'AlphaRetry');
    check.equal(app.commands.caption('format'), 'Retry caption');
    check.equal(await app.commands.execute('format'), 'alpha-retry');
    const retryScope = app.commandScope('alpha');
    check.ok(typeof retryScope.addCommand === 'function');
    // A retry starts a new generation and therefore a new scope object;
    // the failed attempt's scope remains the dead one captured earlier.
    check.ok(retryScope !== firstScope);
    check.ok(captureThrow(() => firstScope.addCommand('late-again', { execute: () => 1 })) instanceof Error);
    const retryHandle = retryScope.addCommand('alpha-late', {
      label: 'Alpha late',
      execute: () => 'alpha-late'
    });
    check.equal(app.commands.label('alpha-late'), 'Alpha late');
    retryHandle.dispose();
    check.equal(app.commands.hasCommand('alpha-late'), false);

    // The interleaved beta contribution and the base service survive.
    check.equal(await app.commands.execute('beta-only'), 'beta-only');
    check.ok(await app.resolveRequiredService(baseToken) === baseService);
    check.ok(app.listPlugins().includes('alpha'));
    check.ok(app.listPlugins().includes('beta'));
  });

  // -----------------------------------------------------------------------
  // dependency_unload: cascade graph, consumer-first order, optional
  // edges, same-token provider override, diamond dedup.
  // -----------------------------------------------------------------------
  await check.group('dependency_unload', async () => {
    // --- Canonical core / formatter / preview chain + inspector ----------
    const app = makeApp(P);
    const events = trackChanges(app);
    const listenerLabels = [];
    app.commands.commandChanged.connect((_sender, args) => {
      if (args.id === 'format') {
        listenerLabels.push(app.commands.label('format'));
      }
    });

    // The set-outside builtin bottom contribution.
    app.commands.addCommand('format', {
      label: 'Builtin',
      caption: 'Builtin caption',
      execute: () => 'builtin'
    });

    const coreToken = new P.Token('core-service');
    const formatterToken = new P.Token('formatter-service');
    const deactivateLog = [];
    let coreService = null;

    app.registerPlugin({
      id: 'core',
      provides: coreToken,
      deactivate: pluginApp => {
        deactivateLog.push('core:' + pluginApp.commands.label('format'));
      },
      activate: pluginApp => {
        coreService = { tier: 'core', ping: () => 'core-pong' };
        pluginApp.commandScope('core').addCommand('format', {
          label: 'Core format',
          caption: 'Core caption',
          execute: () => 'core'
        });
        return coreService;
      }
    });

    app.registerPlugin({
      id: 'formatter',
      requires: [coreToken],
      provides: formatterToken,
      deactivate: pluginApp => {
        deactivateLog.push('formatter:' + pluginApp.commands.label('format'));
      },
      activate: (pluginApp, core) => {
        check.ok(core === coreService);
        pluginApp.commandScope('formatter').addCommand('format', {
          label: 'Formatter format',
          caption: 'Formatter caption',
          execute: () => core.ping() + '+formatter'
        });
        return { tier: 'formatter', core };
      }
    });

    app.registerPlugin({
      id: 'preview',
      requires: [formatterToken],
      deactivate: pluginApp => {
        deactivateLog.push('preview:' + pluginApp.commands.label('format'));
      },
      activate: (pluginApp, formatter) => {
        check.equal(formatter.tier, 'formatter');
        pluginApp.commandScope('preview').addCommand('format', {
          label: 'Preview format',
          caption: 'Preview caption',
          isEnabled: () => true,
          execute: () => formatter.core.ping() + '+preview'
        });
      }
    });

    app.registerPlugin({
      id: 'inspector',
      deactivate: () => {
        deactivateLog.push('inspector-deactivate');
      },
      activate: pluginApp => {
        pluginApp.commandScope('inspector').addCommand('inspect', {
          label: 'Inspector',
          caption: 'Inspect something',
          execute: () => 'inspector-ok'
        });
      }
    });

    await app.activatePlugin('core');
    await app.activatePlugin('formatter');
    await app.activatePlugin('preview');
    await app.activatePlugin('inspector');

    check.equal(app.commands.label('format'), 'Preview format');
    check.equal(app.commands.caption('format'), 'Preview caption');
    check.equal(app.commands.isEnabled('format'), true);
    check.equal(await app.commands.execute('format'), 'core-pong+preview');
    check.equal(app.commands.label('inspect'), 'Inspector');
    check.equal(await app.commands.execute('inspect'), 'inspector-ok');
    check.deepEqual(listenerLabels, [
      'Builtin', 'Core format', 'Formatter format', 'Preview format'
    ]);

    // Direct (non-cascade) unload of core is refused while consumers live;
    // command, service and plugin state all remain unchanged.
    const eventCountBeforeReject = events.length;
    await check.rejects(
      () => app.unloadPlugin('core', { cascade: false }),
      error => error instanceof Error && /consumed/i.test(error.message)
    );
    check.equal(app.commands.label('format'), 'Preview format');
    check.equal(await app.commands.execute('format'), 'core-pong+preview');
    check.equal(app.commands.label('inspect'), 'Inspector');
    check.equal(deactivateLog.length, 0);
    check.equal(events.length, eventCountBeforeReject);
    check.ok(typeof app.commandScope('core').addCommand === 'function');

    // Cascade unload cleans consumers before providers in id-tie order.
    const unloadStartEvents = events.length;
    const cleaned = await app.unloadPlugin('core', { cascade: true });
    check.deepEqual(cleaned, ['preview', 'formatter', 'core']);

    // Every deactivate observed only the restored set-outside builtin.
    check.deepEqual(deactivateLog, [
      'preview:Builtin',
      'formatter:Builtin',
      'core:Builtin'
    ]);

    // Exactly one coalesced, sorted signal for the one changed command id;
    // the listener also saw the restored builtin.
    check.deepEqual(events.slice(unloadStartEvents), [
      { id: 'format', type: 'changed' }
    ]);
    check.deepEqual(listenerLabels, [
      'Builtin', 'Core format', 'Formatter format', 'Preview format', 'Builtin'
    ]);

    // The lower builtin is usable again and the independent inspector is
    // untouched and still executable.
    check.equal(app.commands.label('format'), 'Builtin');
    check.equal(app.commands.caption('format'), 'Builtin caption');
    check.equal(await app.commands.execute('format'), 'builtin');
    check.equal(app.commands.label('inspect'), 'Inspector');
    check.equal(await app.commands.execute('inspect'), 'inspector-ok');

    // Plugins remain listed but are no longer active; old scopes are dead.
    check.deepEqual(app.listPlugins(), ['core', 'formatter', 'preview', 'inspector']);
    check.ok(captureThrow(() => app.commandScope('core')) instanceof Error);
    check.ok(captureThrow(() => app.commandScope('formatter')) instanceof Error);
    check.ok(captureThrow(() => app.commandScope('preview')) instanceof Error);
    check.ok(app.hasPlugin('inspector'));

    // resolveRequiredService can re-activate the unloaded provider and the
    // plugin gets a fresh scope/generation.
    await app.activatePlugin('core');
    check.equal(app.commands.label('format'), 'Core format');
    check.equal(await app.commands.execute('format'), 'core');
    check.ok(await app.resolveRequiredService(coreToken) === coreService);
    check.equal(await app.commands.execute('inspect'), 'inspector-ok');

    // --- Real optional dependency (null) and same-token override --------
    const app2 = makeApp(P);
    const optionalToken = new P.Token('optional-service');
    let optionalArg = 'not-set';
    app2.registerPlugin({
      id: 'opt-consumer',
      optional: [optionalToken],
      activate: (pluginApp, missing) => {
        optionalArg = missing;
        pluginApp.commandScope('opt-consumer').addCommand('opt-cmd', {
          label: 'Optional command',
          execute: () => 'opt-ok'
        });
      }
    });
    await app2.activatePlugin('opt-consumer');
    check.equal(optionalArg, null);
    check.equal(await app2.commands.execute('opt-cmd'), 'opt-ok');

    // A provider for the optional token is registered and activated only
    // after the consumer resolved null; no edge was formed.
    app2.registerPlugin({
      id: 'opt-provider',
      provides: optionalToken,
      activate: () => ({ optional: true })
    });
    await app2.activatePlugin('opt-provider');
    check.deepEqual(await app2.unloadPlugin('opt-provider', { cascade: false }),
      ['opt-provider']);
    check.equal(app2.commands.hasCommand('opt-cmd'), true);
    check.equal(await app2.commands.execute('opt-cmd'), 'opt-ok');
    check.ok(app2.hasPlugin('opt-provider'));

    // A required edge captures the actual provider identity at activation.
    const sharedToken = new P.Token('shared-service');
    app2.registerPlugin({
      id: 'p1',
      provides: sharedToken,
      activate: () => ({ who: 'p1' })
    });
    let capturedShared = null;
    app2.registerPlugin({
      id: 'c1',
      requires: [sharedToken],
      activate: (pluginApp, service) => {
        capturedShared = service;
        pluginApp.commandScope('c1').addCommand('c1-cmd', {
          execute: () => 'c1-ok'
        });
      }
    });
    await app2.activatePlugin('c1');
    check.ok(capturedShared && capturedShared.who === 'p1');

    // A later provider for the same token overrides the service map.
    app2.registerPlugin({
      id: 'p2',
      provides: sharedToken,
      activate: () => ({ who: 'p2' })
    });
    await app2.activatePlugin('p2');
    check.ok((await app2.resolveRequiredService(sharedToken)).who === 'p2');

    // The recorded c1 -> p1 edge is not rewritten by the later provider.
    await check.rejects(
      () => app2.unloadPlugin('p1', { cascade: false }),
      error => error instanceof Error && /consumed/i.test(error.message)
    );
    check.equal(await app2.commands.execute('c1-cmd'), 'c1-ok');
    const sharedCleanup = await app2.unloadPlugin('p1', { cascade: true });
    check.deepEqual(sharedCleanup, ['c1', 'p1']);
    check.ok(captureThrow(() => app2.commandScope('c1')) instanceof Error);
    check.ok(app2.hasPlugin('p2'));
    check.ok((await app2.resolveRequiredService(sharedToken)).who === 'p2');

    // The later same-token provider has no recorded consumer edge, so it
    // can be unloaded without cascade; resolving the token reactivates it.
    check.deepEqual(await app2.unloadPlugin('p2', { cascade: false }), ['p2']);
    check.equal((await app2.resolveRequiredService(sharedToken)).who, 'p2');

    // --- Diamond dependency graph: each node once, lex tie-break ---------
    const app3 = makeApp(P);
    const dToken = new P.Token('d-service');
    const bToken = new P.Token('b-service');
    const cToken = new P.Token('c-service');
    const diamondLog = [];
    app3.registerPlugin({
      id: 'd',
      provides: dToken,
      deactivate: () => { diamondLog.push('d'); },
      activate: () => ({})
    });
    app3.registerPlugin({
      id: 'b',
      requires: [dToken],
      provides: bToken,
      deactivate: () => { diamondLog.push('b'); },
      activate: () => ({})
    });
    app3.registerPlugin({
      id: 'c',
      requires: [dToken],
      provides: cToken,
      deactivate: () => { diamondLog.push('c'); },
      activate: () => ({})
    });
    app3.registerPlugin({
      id: 'a',
      requires: [bToken, cToken],
      deactivate: () => { diamondLog.push('a'); },
      activate: () => ({})
    });
    await app3.activatePlugin('a');
    const diamondOrder = await app3.unloadPlugin('d', { cascade: true });
    check.deepEqual(diamondOrder, ['a', 'b', 'c', 'd']);
    check.deepEqual(diamondLog, ['a', 'b', 'c', 'd']);
  });

  // -----------------------------------------------------------------------
  // cleanup_recovery: AggregateError ordering, failed-unload reactivation,
  // unload-window guards, in-flight activation guard, empty results.
  // -----------------------------------------------------------------------
  await check.group('cleanup_recovery', async () => {
    // --- Deactivate failures aggregate in cleanup order; cleanup still
    // completes and the plugins can be reactivated afterwards. ----------
    const app = makeApp(P);
    const events = trackChanges(app);
    app.commands.addCommand('format', {
      label: 'Builtin',
      execute: () => 'builtin'
    });
    const chainToken = new P.Token('chain-service');
    const errorPb = new Error('deactivate failure from pb');
    const errorPa = new Error('deactivate failure from pa');
    const deactivateCalls = [];

    app.registerPlugin({
      id: 'pa',
      provides: chainToken,
      deactivate: () => {
        deactivateCalls.push('pa');
        throw errorPa;
      },
      activate: pluginApp => {
        pluginApp.commandScope('pa').addCommand('format', {
          label: 'Pa',
          execute: () => 'pa'
        });
        return { pa: true };
      }
    });
    app.registerPlugin({
      id: 'pb',
      requires: [chainToken],
      deactivate: () => {
        deactivateCalls.push('pb');
        throw errorPb;
      },
      activate: pluginApp => {
        pluginApp.commandScope('pb').addCommand('format', {
          label: 'Pb',
          execute: () => 'pb'
        });
      }
    });
    await app.activatePlugin('pb');
    check.equal(app.commands.label('format'), 'Pb');
    check.deepEqual(events.filter(e => e.id === 'format').map(e => e.type),
      ['added', 'changed', 'changed']);

    let aggregate = null;
    try {
      await app.unloadPlugin('pa', { cascade: true });
    } catch (error) {
      aggregate = error;
    }
    check.ok(aggregate instanceof Error);
    check.equal(aggregate.name, 'AggregateError');
    check.equal(Array.isArray(aggregate.errors), true);
    check.equal(aggregate.errors.length, 2);
    // Cleanup order is [pb, pa], so original errors are preserved in it.
    check.ok(aggregate.errors[0] === errorPb);
    check.ok(aggregate.errors[1] === errorPa);
    check.deepEqual(deactivateCalls, ['pb', 'pa']);

    // Despite the rejected unload, all contributions were revoked and the
    // outside builtin is restored with a single coalesced signal.
    check.equal(app.commands.label('format'), 'Builtin');
    check.equal(await app.commands.execute('format'), 'builtin');
    check.deepEqual(events.filter(e => e.id === 'format').map(e => e.type),
      ['added', 'changed', 'changed', 'changed']);
    check.ok(captureThrow(() => app.commandScope('pa')) instanceof Error);
    check.ok(captureThrow(() => app.commandScope('pb')) instanceof Error);
    check.deepEqual(app.listPlugins(), ['pa', 'pb']);

    // Reactivation after a failed unload works with fresh generations.
    await app.activatePlugin('pa');
    check.equal(app.commands.label('format'), 'Pa');
    check.equal(await app.commands.execute('format'), 'pa');
    await app.activatePlugin('pb');
    check.equal(app.commands.label('format'), 'Pb');
    check.equal(await app.commands.execute('format'), 'pb');
    check.ok(await app.resolveRequiredService(chainToken) &&
      (await app.resolveRequiredService(chainToken)).pa === true);

    // --- During deactivate: queries/outside commands work, while
    // activation, registration and nested unload are refused. -----------
    const app2 = makeApp(P);
    app2.commands.addCommand('format', {
      label: 'Builtin',
      execute: () => 'builtin'
    });
    app2.registerPlugin({
      id: 'outsider',
      activate: pluginApp => {
        pluginApp.commandScope('outsider').addCommand('outside-cmd', {
          label: 'Outside',
          execute: () => 'outside-ok'
        });
      }
    });
    await app2.activatePlugin('outsider');

    const guard = {};
    let nestedUnloadError = null;
    app2.registerPlugin({
      id: 'root',
      activate: pluginApp => {
        pluginApp.commandScope('root').addCommand('format', {
          label: 'Root',
          execute: () => 'root'
        });
      },
      deactivate: async pluginApp => {
        // Visible state is already restored before the first deactivate.
        guard.label = pluginApp.commands.label('format');
        guard.hasOutside = pluginApp.commands.hasCommand('outside-cmd');
        guard.outsideResult = await pluginApp.commands.execute('outside-cmd');

        try {
          await pluginApp.activatePlugin('outsider');
          guard.activate = 'unexpectedly resolved';
        } catch (error) {
          guard.activate = error.message;
        }

        try {
          pluginApp.registerPlugin({ id: 'latecomer', activate: () => undefined });
          guard.register = 'unexpectedly registered';
        } catch (error) {
          guard.register = error.message;
        }

        try {
          await pluginApp.unloadPlugin('root', { cascade: false });
          guard.nestedUnload = 'unexpectedly resolved';
        } catch (error) {
          nestedUnloadError = error;
          guard.nestedUnload = error.message;
        }
      }
    });
    await app2.activatePlugin('root');
    const rootOrder = await app2.unloadPlugin('root');
    check.deepEqual(rootOrder, ['root']);
    check.ok(nestedUnloadError instanceof Error);
    check.equal(guard.label, 'Builtin');
    check.equal(guard.hasOutside, true);
    check.equal(guard.outsideResult, 'outside-ok');
    check.ok(typeof guard.activate === 'string' && /unload/i.test(guard.activate));
    check.ok(typeof guard.register === 'string' && /unload/i.test(guard.register));
    check.ok(typeof guard.nestedUnload === 'string' && /in progress/i.test(guard.nestedUnload));
    check.equal(app2.hasPlugin('latecomer'), false);
    check.equal(app2.commands.label('format'), 'Builtin');
    check.equal(await app2.commands.execute('format'), 'builtin');
    check.equal(await app2.commands.execute('outside-cmd'), 'outside-ok');
    check.ok(app2.hasPlugin('root'));
    check.ok(app2.hasPlugin('outsider'));

    // --- In-flight activation blocks unload; empty results and unknown
    // rejection follow the specified contract. -------------------------
    const app3 = makeApp(P);
    app3.commands.addCommand('format', {
      label: 'Builtin',
      execute: () => 'builtin'
    });
    app3.registerPlugin({
      id: 'target',
      activate: pluginApp => {
        pluginApp.commandScope('target').addCommand('format', {
          label: 'Target',
          execute: () => 'target'
        });
      }
    });
    await app3.activatePlugin('target');

    const pendingGate = deferred();
    const pendingEntered = deferred();
    app3.registerPlugin({
      id: 'pending',
      activate: async () => {
        pendingEntered.resolve();
        await pendingGate.promise;
      }
    });
    const pendingActivation = app3.activatePlugin('pending');
    pendingActivation.catch(() => undefined);
    await pendingEntered.promise;

    await check.rejects(
      () => app3.unloadPlugin('target'),
      error => error instanceof Error && /activation[\s\S]*in progress/i.test(error.message)
    );
    // State unchanged after the blocked unload.
    check.equal(app3.commands.label('format'), 'Target');
    check.equal(await app3.commands.execute('format'), 'target');
    check.ok(app3.commandScope('target') && typeof app3.commandScope('target').addCommand === 'function');
    check.ok(app3.hasPlugin('pending'));

    // Once the activation settles, cleanup proceeds.
    pendingGate.resolve();
    await pendingActivation;
    check.deepEqual(await app3.unloadPlugin('target'), ['target']);
    check.equal(app3.commands.label('format'), 'Builtin');

    // A registered but never activated plugin cleans up to [].
    app3.registerPlugin({ id: 'idle', activate: () => undefined });
    check.deepEqual(await app3.unloadPlugin('idle'), []);

    // An already unloaded plugin also resolves to [].
    check.deepEqual(await app3.unloadPlugin('target'), []);

    // Unknown ids reject.
    await check.rejects(
      () => app3.unloadPlugin('unknown-plugin'),
      error => error instanceof Error && /not registered/i.test(error.message)
    );

    // Cascade with nothing to cascade still returns the target order.
    app3.registerPlugin({
      id: 'solo',
      activate: pluginApp => {
        pluginApp.commandScope('solo').addCommand('solo-cmd', { execute: () => 'solo' });
      }
    });
    await app3.activatePlugin('solo');
    check.deepEqual(await app3.unloadPlugin('solo', { cascade: true }), ['solo']);
    check.equal(app3.commands.hasCommand('solo-cmd'), false);
  });
}
