/*
 * Plugin command workbench — an operable demo of layered command
 * contributions, plugin scopes, dependency-aware unloading and recovery.
 *
 * Before opening examples/plugin-workbench.html, build the offline bundle:
 *
 *   node task_support/build.cjs
 *
 * The page loads ../.task-build/phosphor.js, which exposes the real
 * Phosphor `P.Application`, `P.CommandRegistry`, `P.Token` and `P.Widget`.
 * No network access or package install is required.
 *
 * API demonstrated here
 * ---------------------
 *  app.commands.addCommand(id, options)
 *      Direct (built-in) bottom contribution. Keeps the original
 *      duplicate-id error: it throws while the id has ANY live layer.
 *      Returns an IDisposable which removes only that registration.
 *
 *  app.commandScope(pluginId)
 *      Returns { addCommand(id, options) } bound to the plugin's current
 *      activation generation. The signature and returned disposable are
 *      identical to CommandRegistry.addCommand(). Only registered plugins
 *      that are activating or active may obtain/use a scope; unknown,
 *      dormant or unloaded plugins throw. The scope stays valid across
 *      `await` inside activate() because it is not tied to a global
 *      "current plugin".
 *
 *  app.unloadPlugin(id, { cascade: false })
 *      Returns Promise<string[]> of the actually cleaned plugin ids in
 *      consumer-before-provider order. Unknown ids reject; never-activated
 *      or already-unloaded plugins resolve to []. With cascade:false an
 *      active consumer of the target's services rejects and nothing
 *      changes; with cascade:true the consumer closure is unloaded too.
 *      Plugins stay in app.listPlugins() and can be activated again.
 *
 *  IPlugin.deactivate(app)
 *      Optional hook awaited in cleanup order after all of the set's
 *      command layers/scopes are invalidated. Failures are aggregated
 *      into an AggregateError (errors in cleanup order) while cleanup
 *      continues.
 */
const app = new P.Application({ shell: new P.Widget() });

const logEl = document.getElementById('log');
const stateEl = document.getElementById('state');

function log(message) {
  const line = `[${new Date().toLocaleTimeString()}] ${message}\n`;
  logEl.textContent += line;
  console.log(message);
}

function renderState() {
  if (app.commands.hasCommand('format')) {
    stateEl.textContent =
      `format -> label="${app.commands.label('format')}"\n` +
      `caption="${app.commands.caption('format')}"\n` +
      `enabled=${app.commands.isEnabled('format')} ` +
      `visible=${app.commands.isVisible('format')}`;
  } else {
    stateEl.textContent = 'format -> (no live contributions)';
  }
}

function wire(id, handler) {
  const button = document.getElementById(id);
  button.addEventListener('click', () => {
    Promise.resolve()
      .then(handler)
      .catch(error => {
        if (error && error.name === 'AggregateError') {
          log(`unload rejected with AggregateError: ${error.message}`);
          (error.errors || []).forEach((item, i) => {
            log(`  error[${i}] (cleanup order): ${item && item.message ? item.message : item}`);
          });
        } else {
          log(`ERROR: ${error && error.message ? error.message : error}`);
        }
        renderState();
      });
  });
}

// Log every visible command transition. The listener queries the registry
// after the visible stack state has been committed, so the label it reads
// is always the same layer the UI and execute() would use.
app.commands.commandChanged.connect((_sender, args) => {
  if (args.id === 'format' || args.id === 'inspect') {
    log(`commandChanged ${args.id}: ${args.type} ` +
        `(current label "${app.commands.label(args.id)}")`);
    renderState();
  }
});

// ---------------------------------------------------------------------------
// The direct built-in bottom layer for `format`.
// ---------------------------------------------------------------------------
const builtinHandle = app.commands.addCommand('format', {
  label: 'Builtin format',
  caption: 'The application-provided default formatter',
  isEnabled: () => true,
  execute: args => `builtin format ran with value=${(args && args.value) || 0}`
});
log('registered direct bottom command "format" (disposable tracked)');

// ---------------------------------------------------------------------------
// Services and the canonical plugin chain.
//
// core provides the `core-service`; formatter consumes it and provides
// `formatter-service`; preview consumes formatter; inspector is
// independent. Each plugin stacks one `format` layer through its scope.
// ---------------------------------------------------------------------------
const coreToken = new P.Token('core-service');
const formatterToken = new P.Token('formatter-service');

// Handles returned by scope.addCommand(), kept so the "dispose middle
// layer" button can remove exactly the formatter contribution.
const handles = { core: null, formatter: null, preview: null, inspector: null };
let coreService = null;

app.registerPlugin({
  id: 'core',
  provides: coreToken,
  deactivate(pluginApp) {
    // All layers of the cleanup set are already detached, so this reads
    // the restored outside built-in.
    log(`deactivate core: format label is now "${pluginApp.commands.label('format')}"`);
  },
  activate(pluginApp) {
    coreService = { tier: 'core', ping: () => 'core-pong' };
    const scope = pluginApp.commandScope('core');
    handles.core = scope.addCommand('format', {
      label: 'Core format',
      caption: 'Core service-backed formatter',
      execute: () => 'core format'
    });
    log('core activated: scope added "format" layer (Core)');
    return coreService;
  }
});

app.registerPlugin({
  id: 'formatter',
  requires: [coreToken],
  provides: formatterToken,
  deactivate(pluginApp) {
    log(`deactivate formatter: format label is now "${pluginApp.commands.label('format')}"`);
  },
  activate(pluginApp, core) {
    const scope = pluginApp.commandScope('formatter');
    handles.formatter = scope.addCommand('format', {
      label: 'Formatter format',
      caption: 'Formatter overlays core',
      execute: () => core.ping() + ' -> formatter format'
    });
    log('formatter activated: consumed core-service, added "format" layer (Formatter)');
    return { tier: 'formatter', core };
  }
});

app.registerPlugin({
  id: 'preview',
  requires: [formatterToken],
  deactivate(pluginApp) {
    log(`deactivate preview: format label is now "${pluginApp.commands.label('format')}"`);
  },
  activate(pluginApp, formatter) {
    // An async activate could keep this same `scope` across awaits; the
    // demo registers synchronously but uses the scope exactly as an
    // async activation would.
    const scope = pluginApp.commandScope('preview');
    handles.preview = scope.addCommand('format', {
      label: 'Preview format',
      caption: 'Topmost preview overlay',
      isEnabled: () => true,
      execute: () => formatter.core.ping() + ' -> preview format'
    });
    log('preview activated: consumed formatter-service, added "format" layer (Preview)');
  }
});

app.registerPlugin({
  id: 'inspector',
  deactivate(pluginApp) {
    log(`deactivate inspector: inspect label is "${pluginApp.commands.label('inspect')}"`);
  },
  activate(pluginApp) {
    const scope = pluginApp.commandScope('inspector');
    handles.inspector = scope.addCommand('inspect', {
      label: 'Inspect workbench',
      caption: 'Independent inspector command',
      execute: () => 'inspector executed independently'
    });
    log('inspector activated: added independent "inspect" command');
  }
});

// Activate the chain in dependency order. Activation of formatter/preview
// resolves their required providers automatically if needed.
async function activateChain() {
  await app.activatePlugin('core');
  await app.activatePlugin('formatter');
  await app.activatePlugin('preview');
  await app.activatePlugin('inspector');
  renderState();
  log('chain active; current format layer is the last registered survivor');
}

// ---------------------------------------------------------------------------
// Button wiring.
// ---------------------------------------------------------------------------
wire('run-format', async () => {
  const result = await app.commands.execute('format', { value: 42 });
  log(`execute("format") -> ${JSON.stringify(result)}`);
  if (app.commands.hasCommand('inspect')) {
    log(`execute("inspect") -> ${JSON.stringify(await app.commands.execute('inspect'))}`);
  }
});

wire('inspect-state', () => {
  renderState();
  log(`listCommands(): ${app.commands.listCommands().join(', ')}`);
  log(`isEnabled(format)=${app.commands.isEnabled('format')} ` +
      `isToggled(format)=${app.commands.isToggled('format')} ` +
      `isVisible(format)=${app.commands.isVisible('format')}`);
});

wire('activate-chain', async () => {
  await activateChain();
});

wire('dispose-middle', () => {
  const handle = handles.formatter;
  if (!handle) {
    log('formatter layer handle not available; activate the chain first');
    return;
  }
  if (handle.isDisposed) {
    log('formatter layer already disposed (duplicate dispose is a no-op)');
    return;
  }
  handle.dispose(); // removes only the hidden Formatter layer
  handle.dispose(); // repeated disposal is harmless
  log('disposed the hidden formatter layer; top layer and signals unaffected unless it was top');
  renderState();
});

wire('unload-no-cascade', async () => {
  // Default { cascade: false }: formatter and preview still consume core,
  // so this rejects without changing any state.
  const cleaned = await app.unloadPlugin('core');
  log(`unload core (no cascade) unexpectedly resolved: ${cleaned.join(', ')}`);
});

wire('unload-cascade', async () => {
  const order = await app.unloadPlugin('core', { cascade: true });
  log(`cascade unload cleaned in order: ${order.join(' -> ')}`);
  log('plugins still registered: ' + app.listPlugins().join(', '));
  renderState();
});

wire('reactivate-chain', async () => {
  // Unloaded plugins remain registered; activating them again issues new
  // scopes and fresh layers. The old scope objects can no longer add.
  await activateChain();
});

wire('clear-log', () => {
  logEl.textContent = '';
});

// Initial state for the first paint.
renderState();
log('workbench ready: click "Activate plugin chain" to stack the overlays');
log('direct builtin "format" disposable is active; open the console for details');
