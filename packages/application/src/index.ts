/*-----------------------------------------------------------------------------
| Copyright (c) 2014-2017, PhosphorJS Contributors
|
| Distributed under the terms of the BSD 3-Clause License.
|
| The full license is in the file LICENSE, distributed with this software.
|----------------------------------------------------------------------------*/
import {
  CommandRegistry
} from '@phosphor/commands';

import {
  PromiseDelegate, Token
} from '@phosphor/coreutils';

import {
  DisposableSet, IDisposable
} from '@phosphor/disposable';

import {
  ContextMenu, Menu, Widget
} from '@phosphor/widgets';


/**
 * A user-defined application plugin.
 *
 * #### Notes
 * Plugins are the foundation for building an extensible application.
 *
 * Plugins consume and provide "services", which are nothing more than
 * concrete implementations of interfaces and/or abstract types.
 *
 * Unlike regular imports and exports, which tie the service consumer
 * to a particular implementation of the service, plugins decouple the
 * service producer from the service consumer, allowing an application
 * to be easily customized by third parties in a type-safe fashion.
 */
export
interface IPlugin<T, U> {
  /**
   * The human readable id of the plugin.
   *
   * #### Notes
   * This must be unique within an application.
   */
  id: string;

  /**
   * Whether the plugin should be activated on application start.
   *
   * #### Notes
   * The default is `false`.
   */
  autoStart?: boolean;

  /**
   * The types of required services for the plugin, if any.
   *
   * #### Notes
   * These tokens correspond to the services that are required by
   * the plugin for correct operation.
   *
   * When the plugin is activated, a concrete instance of each type
   * will be passed to the `activate()` function, in the order they
   * are specified in the `requires` array.
   */
  requires?: Token<any>[];

  /**
   * The types of optional services for the plugin, if any.
   *
   * #### Notes
   * These tokens correspond to the services that can be used by the
   * plugin if available, but are not necessarily required.
   *
   * The optional services will be passed to the `activate()` function
   * following all required services. If an optional service cannot be
   * resolved, `null` will be passed in its place.
   */
  optional?: Token<any>[];

  /**
   * The type of service provided by the plugin, if any.
   *
   * #### Notes
   * This token corresponds to the service exported by the plugin.
   *
   * When the plugin is activated, the return value of `activate()`
   * is used as the concrete instance of the type.
   */
  provides?: Token<U>;

  /**
   * A function invoked to activate the plugin.
   *
   * @param app - The application which owns the plugin.
   *
   * @param args - The services specified by the `requires` property.
   *
   * @returns The provided service, or a promise to the service.
   *
   * #### Notes
   * This function will be called whenever the plugin is manually
   * activated, or when another plugin being activated requires
   * the service it provides.
   *
   * This function will not be called unless all of its required
   * services can be fulfilled.
   *
   * Command contributions made through `app.commandScope(id)` during
   * this call are tied to the activation attempt: if the returned
   * promise rejects, all of them are revoked. The scope remains usable
   * across `await` points within the same activation.
   */
  activate: (app: T, ...args: any[]) => U | Promise<U>;

  /**
   * A function invoked when the plugin is unloaded.
   *
   * @param app - The application which owns the plugin.
   *
   * @returns Nothing, or a promise which resolves when deactivation
   *   is complete.
   *
   * #### Notes
   * This is called by `Application.unloadPlugin()` after all of the
   * plugin's command contributions and command scopes have been
   * invalidated and the restored lower command layers are visible.
   * Plugins are deactivated in consumer-before-provider order. If the
   * hook throws or rejects, cleanup of the remaining plugins still
   * proceeds and the unload promise rejects with an `AggregateError`
   * containing the original errors in cleanup order.
   *
   * The plugin remains registered after unloading and may be activated
   * again (for example, when a required service is resolved).
   */
  deactivate?: (app: T) => void | Promise<void>;
}


/**
 * A class for creating pluggable applications.
 *
 * #### Notes
 * The `Application` class is useful when creating large, complex
 * UI applications with the ability to be safely extended by third
 * party code via plugins.
 */
export
class Application<T extends Widget> {
  /**
   * Construct a new application.
   *
   * @param options - The options for creating the application.
   */
  constructor(options: Application.IOptions<T>) {
    // Create the application command registry.
    let commands = new CommandRegistry();

    // Create the application context menu.
    let renderer = options.contextMenuRenderer;
    let contextMenu = new ContextMenu({ commands, renderer });

    // Initialize the application state.
    this.commands = commands;
    this.contextMenu = contextMenu;
    this.shell = options.shell;
  }

  /**
   * The application command registry.
   */
  readonly commands: CommandRegistry;

  /**
   * The application context menu.
   */
  readonly contextMenu: ContextMenu;

  /**
   * The application shell widget.
   *
   * #### Notes
   * The shell widget is the root "container" widget for the entire
   * application. It will typically expose an API which allows the
   * application plugins to insert content in a variety of places.
   */
  readonly shell: T;

  /**
   * A promise which resolves after the application has started.
   *
   * #### Notes
   * This promise will resolve after the `start()` method is called,
   * when all the bootstrapping and shell mounting work is complete.
   */
  get started(): Promise<void> {
    return this._delegate.promise;
  }

  /**
   * Test whether a plugin is registered with the application.
   *
   * @param id - The id of the plugin of interest.
   *
   * @returns `true` if the plugin is registered, `false` otherwise.
   */
  hasPlugin(id: string): boolean {
    return id in this._pluginMap;
  }

  /**
   * List the IDs of the plugins registered with the application.
   *
   * @returns A new array of the registered plugin IDs.
   */
  listPlugins(): string[] {
    return Object.keys(this._pluginMap);
  }

  /**
   * Register a plugin with the application.
   *
   * @param plugin - The plugin to register.
   *
   * #### Notes
   * An error will be thrown if a plugin with the same id is already
   * registered, or if the plugin has a circular dependency.
   *
   * If the plugin provides a service which has already been provided
   * by another plugin, the new service will override the old service.
   */
  registerPlugin(plugin: IPlugin<this, any>): void {
    // Reject registration while an unload is in progress.
    if (this._unloading) {
      throw new Error('Cannot register a plugin while an unload operation is in progress.');
    }

    // Throw an error if the plugin id is already registered.
    if (plugin.id in this._pluginMap) {
      throw new Error(`Plugin '${plugin.id}' is already registered.`);
    }

    // Create the normalized plugin data.
    let data = Private.createPluginData(plugin);

    // Ensure the plugin does not cause a cyclic dependency.
    Private.ensureNoCycle(data, this._pluginMap, this._serviceMap);

    // Add the service token to the service map.
    if (data.provides) {
      this._serviceMap.set(data.provides, data.id);
    }

    // Add the plugin to the plugin map.
    this._pluginMap[data.id] = data;
  }

  /**
   * Register multiple plugins with the application.
   *
   * @param plugins - The plugins to register.
   *
   * #### Notes
   * This calls `registerPlugin()` for each of the given plugins.
   */
  registerPlugins(plugins: IPlugin<this, any>[]): void {
    for (let plugin of plugins) {
      this.registerPlugin(plugin);
    }
  }

  /**
   * Get a command scope for a plugin.
   *
   * @param pluginId - The id of the plugin whose command contributions
   *   are managed by the scope.
   *
   * @returns A scope whose `addCommand()` adds a layered command
   *   contribution owned by the plugin's current activation attempt.
   *
   * @throws An error if the plugin is unknown, has never been activated
   *   and is not currently activating, or has been unloaded and its
   *   previous scope generation invalidated.
   *
   * #### Notes
   * The returned scope uses the same `addCommand(id, options)` signature
   * and returns the same kind of disposable as `CommandRegistry.addCommand()`.
   * Each registration is one layer in a per-id stack; the most recently
   * registered surviving layer is the current command for every query and
   * execution entry point.
   *
   * A scope obtained while `activate()` is pending stays valid across
   * `await` points because it is bound to the activation generation rather
   * than a global "current plugin". If that activation fails, or the plugin
   * is unloaded, the generation is invalidated: the scope's `addCommand()`
   * throws and every contribution from the generation is revoked. A retry
   * starts a new generation and a new scope.
   */
  commandScope(pluginId: string): Application.ICommandScope {
    let data = this._pluginMap[pluginId];
    if (!data) {
      throw new Error(`Plugin '${pluginId}' is not registered.`);
    }
    let generation = data.generation;
    if (!generation || !generation.alive) {
      throw new Error(`Plugin '${pluginId}' is not active and is not currently activating.`);
    }
    // Return the stable scope handle for this generation; a new activation
    // attempt creates a new generation and therefore a new scope.
    if (!generation.scope) {
      generation.scope = new Private.PluginCommandScope(this.commands, generation);
    }
    return generation.scope;
  }

  /**
   * Unload a registered plugin and, optionally, its active consumers.
   *
   * @param id - The id of the plugin to unload.
   *
   * @param options - Unload options.
   *
   * @returns A promise resolving to the ids actually cleaned up, in
   *   consumer-before-provider cleanup order.
   *
   * #### Notes
   * An unknown id rejects. A registered plugin which has never been
   * activated, or which was already unloaded, resolves to an empty array.
   *
   * With `cascade` false (the default), the call rejects if any active
   * plugin directly or indirectly holds a service provided by the target;
   * in that case no command, service, or plugin state changes. With
   * `cascade` true, the transitive closure of active consumers is unloaded
   * together with the target.
   *
   * Dependency edges are fixed when a plugin successfully activates using
   * the provider identity it actually received; an optional service which
   * resolves to `null` creates no edge, and a later provider registered for
   * the same token never rewrites an existing edge.
   *
   * The command contributions and scopes of every plugin in the cleanup
   * set are invalidated before the first `deactivate()` call or command
   * change signal; restored lower layers are then visible everywhere.
   * Command change notifications are emitted once per affected command id
   * in lexicographic id order. `deactivate()` hooks are awaited one at a
   * time in cleanup order; failures are collected and cleanup continues,
   * and the returned promise rejects with an `AggregateError` whose
   * `errors` array preserves the original errors in cleanup order.
   *
   * Plugins remain in `listPlugins()` after unloading; they are no longer
   * active services and may be activated again by `activatePlugin()` or
   * `resolveRequiredService()`.
   */
  unloadPlugin(
    id: string,
    options: Application.IUnloadOptions = {}
  ): Promise<string[]> {
    return this._unloadPlugin(id, options.cascade === true);
  }

  /**
   * The internal implementation of `unloadPlugin()`.
   */
  private async _unloadPlugin(id: string, cascade: boolean): Promise<string[]> {
    // Nested/re-entrant unload calls are rejected while cleanup is running.
    if (this._unloading) {
      throw new Error('An unload operation is already in progress.');
    }

    let data = this._pluginMap[id];
    if (!data) {
      return Promise.reject(new Error(`Plugin '${id}' is not registered.`));
    }

    // Unloading is not supported while any activation is still in flight:
    // its service edges and command layers could change the plan.
    if (Private.hasActivationInFlight(this._pluginMap)) {
      throw new Error('Cannot unload plugins while a plugin activation is in progress.');
    }

    // A registered plugin that was never activated, or one that was already
    // unloaded, has no live state to clean up.
    if (!data.activated || !data.generation) {
      return [];
    }

    // Compute the consumer closure and the deterministic cleanup order.
    let plan = Private.planUnload(this._pluginMap, id, cascade);
    if ('error' in plan) {
      throw plan.error;
    }
    let order = plan.order;

    // Enter the unload window: activation, registration, and nested unload
    // are refused for the duration of the cleanup.
    this._unloading = true;
    try {
      // Phase 1: invalidate every scope generation and detach all command
      // layers owned by the cleanup set. The registry commits the visible
      // stack state and emits the sorted, coalesced change signals before
      // any deactivate hook runs.
      let generations = order.map(pluginId => this._pluginMap[pluginId].generation!);
      for (let generation of generations) {
        generation.alive = false;
      }
      this.commands.removeCommandLayers(new Set<Private.IActivationGeneration>(generations));
      for (let generation of generations) {
        // Dispose the tracked registration handles. Their removal callbacks
        // are no-ops for layers already detached in bulk, and repeated
        // disposal remains harmless.
        generation.contributions.dispose();
      }

      // Phase 2: run the optional deactivate hooks in cleanup order,
      // awaiting each one and continuing past failures.
      let errors: any[] = [];
      for (let pluginId of order) {
        let pluginData = this._pluginMap[pluginId];
        try {
          if (pluginData.deactivate) {
            await pluginData.deactivate.call(undefined, this);
          }
        } catch (error) {
          errors.push(error);
        }

        // The plugin stays registered but is no longer an active service;
        // its old generation and dependency edges are discarded.
        pluginData.activated = false;
        pluginData.service = null;
        pluginData.generation = null;
        pluginData.dependencies = [];
      }

      if (errors.length > 0) {
        throw new AggregateError(
          errors,
          `Failed to deactivate ${errors.length} plugin(s) while unloading '${id}'.`
        );
      }

      return order.slice();
    } finally {
      this._unloading = false;
    }
  }

  /**
   * Activate the plugin with the given id.
   *
   * @param id - The ID of the plugin of interest.
   *
   * @returns A promise which resolves when the plugin is activated
   *   or rejects with an error if it cannot be activated.
   */
  activatePlugin(id: string): Promise<void> {
    // Refuse new activations while an unload cleanup is in progress.
    if (this._unloading) {
      return Promise.reject(new Error(
        `Cannot activate plugin '${id}' while an unload operation is in progress.`
      ));
    }

    // Reject the promise if the plugin is not registered.
    let data = this._pluginMap[id];
    if (!data) {
      return Promise.reject(new Error(`Plugin '${id}' is not registered.`));
    }

    // Resolve immediately if the plugin is already activated.
    if (data.activated) {
      return Promise.resolve(undefined);
    }

    // Return the pending resolver promise if it exists.
    if (data.promise) {
      return data.promise;
    }

    // Begin a fresh activation generation. Scope objects bound to previous
    // attempts are invalidated when this attempt settles.
    let generation = Private.createGeneration(data.id);
    data.generation = generation;

    // Capture the provider identity selected for each service slot at the
    // start of the attempt. Resolution uses these same map lookups.
    let requiredProviders = data.requires.map(t => this._serviceMap.get(t) || null);
    let optionalProviders = data.optional.map(t => this._serviceMap.get(t) || null);

    // Resolve the required services for the plugin.
    let required = data.requires.map(t => this.resolveRequiredService(t));

    // Resolve the optional services for the plugin.
    let optional = data.optional.map(t => this.resolveOptionalService(t));

    // Create the array of promises to resolve.
    let promises = required.concat(optional);

    // Setup the resolver promise for the plugin.
    data.promise = Promise.all(promises).then(services => {
      // Record the dependency edges from the provider identities actually
      // obtained. An optional slot which received `null` forms no edge.
      let dependencies: string[] = [];
      let addDependency = (providerId: string | null): void => {
        if (providerId && dependencies.indexOf(providerId) === -1) {
          dependencies.push(providerId);
        }
      };
      for (let i = 0; i < data.requires.length; ++i) {
        addDependency(requiredProviders[i]);
      }
      for (let i = 0; i < data.optional.length; ++i) {
        let service = services[data.requires.length + i];
        if (service !== null && service !== undefined) {
          addDependency(optionalProviders[i]);
        }
      }
      data.dependencies = dependencies;

      return data.activate.apply(undefined, [this, ...services]);
    }).then(service => {
      data.service = service;
      data.activated = true;
      data.promise = null;
    }).catch(error => {
      // The activation attempt failed: invalidate its scope generation and
      // revoke every command contribution it registered. Other plugins'
      // layers (including overlays added while this attempt was pending)
      // remain in the stack and keep their positions.
      data.promise = null;
      data.generation = null;
      data.dependencies = [];
      generation.alive = false;
      generation.contributions.dispose();
      throw error;
    });

    // Return the pending resolver promise.
    return data.promise;
  }

  /**
   * Resolve a required service of a given type.
   *
   * @param token - The token for the service type of interest.
   *
   * @returns A promise which resolves to an instance of the requested
   *   service, or rejects with an error if it cannot be resolved.
   *
   * #### Notes
   * Services are singletons. The same instance will be returned each
   * time a given service token is resolved.
   *
   * If the plugin which provides the service has not been activated,
   * resolving the service will automatically activate the plugin.
   *
   * User code will not typically call this method directly. Instead,
   * the required services for the user's plugins will be resolved
   * automatically when the plugin is activated.
   */
  resolveRequiredService<U>(token: Token<U>): Promise<U> {
    // Reject the promise if there is no provider for the type.
    let id = this._serviceMap.get(token);
    if (!id) {
      return Promise.reject(new Error(`No provider for: ${token.name}.`));
    }

    // Resolve immediately if the plugin is already activated.
    let data = this._pluginMap[id];
    if (data.activated) {
      return Promise.resolve(data.service);
    }

    // Otherwise, activate the plugin and wait on the results.
    return this.activatePlugin(id).then(() => data.service);
  }

  /**
   * Resolve an optional service of a given type.
   *
   * @param token - The token for the service type of interest.
   *
   * @returns A promise which resolves to an instance of the requested
   *   service, or `null` if it cannot be resolved.
   *
   * #### Notes
   * Services are singletons. The same instance will be returned each
   * time a given service token is resolved.
   *
   * If the plugin which provides the service has not been activated,
   * resolving the service will automatically activate the plugin.
   *
   * User code will not typically call this method directly. Instead,
   * the optional services for the user's plugins will be resolved
   * automatically when the plugin is activated.
   */
  resolveOptionalService<U>(token: Token<U>): Promise<U | null> {
    // Resolve with `null` if there is no provider for the type.
    let id = this._serviceMap.get(token);
    if (!id) {
      return Promise.resolve(null);
    }

    // Resolve immediately if the plugin is already activated.
    let data = this._pluginMap[id];
    if (data.activated) {
      return Promise.resolve(data.service);
    }

    // Otherwise, activate the plugin and wait on the results.
    return this.activatePlugin(id).then(() => {
      return data.service;
    }).catch(reason => {
      console.error(reason);
      return null;
    });
  }

  /**
   * Start the application.
   *
   * @param options - The options for starting the application.
   *
   * @returns A promise which resolves when all bootstrapping work
   *   is complete and the shell is mounted to the DOM.
   *
   * #### Notes
   * This should be called once by the application creator after all
   * initial plugins have been registered.
   *
   * If a plugin fails to the load, the error will be logged and the
   * other valid plugins will continue to be loaded.
   *
   * Bootstrapping the application consists of the following steps:
   * 1. Activate the startup plugins
   * 2. Wait for those plugins to activate
   * 3. Attach the shell widget to the DOM
   * 4. Add the application event listeners
   */
  start(options: Application.IStartOptions = {}): Promise<void> {
    // Return immediately if the application is already started.
    if (this._started) {
      return this._delegate.promise;
    }

    // Mark the application as started;
    this._started = true;

    // Parse the host id for attaching the shell.
    let hostID = options.hostID || '';

    // Collect the ids of the startup plugins.
    let startups = Private.collectStartupPlugins(this._pluginMap, options);

    // Generate the activation promises.
    let promises = startups.map(id => {
      return this.activatePlugin(id).catch(error => {
        console.error(`Plugin '${id}' failed to activate.`);
        console.error(error);
      });
    });

    // Wait for the plugins to activate, then finalize startup.
    Promise.all(promises).then(() => {
      this.attachShell(hostID);
      this.addEventListeners();
      this._delegate.resolve(undefined);
    });

    // Return the pending delegate promise.
    return this._delegate.promise;
  }

  /**
   * Handle the DOM events for the application.
   *
   * @param event - The DOM event sent to the application.
   *
   * #### Notes
   * This method implements the DOM `EventListener` interface and is
   * called in response to events registered for the application. It
   * should not be called directly by user code.
   */
  handleEvent(event: Event): void {
    switch (event.type) {
    case 'resize':
      this.evtResize(event);
      break;
    case 'keydown':
      this.evtKeydown(event as KeyboardEvent);
      break;
    case 'contextmenu':
      this.evtContextMenu(event as MouseEvent);
      break;
    }
  }

  /**
   * Attach the application shell to the DOM.
   *
   * @param id - The id of the host node for the shell, or `''`.
   *
   * #### Notes
   * If the id is not provided, the document body will be the host.
   *
   * A subclass may reimplement this method as needed.
   */
  protected attachShell(id: string): void {
    Widget.attach(this.shell, (id && document.getElementById(id)) || document.body);
  }

  /**
   * Add the application event listeners.
   *
   * #### Notes
   * The default implementation of this method adds listeners for
   * `'keydown'` and `'resize'` events.
   *
   * A subclass may reimplement this method as needed.
   */
  protected addEventListeners(): void {
    document.addEventListener('contextmenu', this);
    document.addEventListener('keydown', this, true);
    window.addEventListener('resize', this);
  }

  /**
   * A method invoked on a document `'keydown'` event.
   *
   * #### Notes
   * The default implementation of this method invokes the key down
   * processing method of the application command registry.
   *
   * A subclass may reimplement this method as needed.
   */
  protected evtKeydown(event: KeyboardEvent): void {
    this.commands.processKeydownEvent(event);
  }

  /**
   * A method invoked on a document `'contextmenu'` event.
   *
   * #### Notes
   * The default implementation of this method opens the application
   * `contextMenu` at the current mouse position.
   *
   * If the application context menu has no matching content *or* if
   * the shift key is pressed, the default browser context menu will
   * be opened instead.
   *
   * A subclass may reimplement this method as needed.
   */
  protected evtContextMenu(event: MouseEvent): void {
    if (event.shiftKey) {
      return;
    }
    if (this.contextMenu.open(event)) {
      event.preventDefault();
      event.stopPropagation();
    }
  }

  /**
   * A method invoked on a window `'resize'` event.
   *
   * #### Notes
   * The default implementation of this method updates the shell.
   *
   * A subclass may reimplement this method as needed.
   */
  protected evtResize(event: Event): void {
    this.shell.update();
  }

  private _started = false;
  private _unloading = false;
  private _pluginMap = Private.createPluginMap();
  private _serviceMap = Private.createServiceMap();
  private _delegate = new PromiseDelegate<void>();
}


/**
 * The namespace for the `Application` class statics.
 */
export
namespace Application {
  /**
   * An options object for creating an application.
   */
  export
  interface IOptions<T extends Widget> {
    /**
     * The shell widget to use for the application.
     *
     * This should be a newly created and initialized widget.
     *
     * The application will attach the widget to the DOM.
     */
    shell: T;

    /**
     * A custom renderer for the context menu.
     */
    contextMenuRenderer?: Menu.IRenderer;
  }

  /**
   * A scoped interface for adding command contributions owned by a plugin.
   *
   * #### Notes
   * The scope is obtained from `Application.commandScope(pluginId)` and is
   * bound to a single activation generation. Its `addCommand()` method has
   * the same parameters and return value as `CommandRegistry.addCommand()`.
   */
  export
  interface ICommandScope {
    /**
     * Add a layered command contribution to the registry.
     *
     * @param id - The id of the command to add.
     *
     * @param options - The options for the command.
     *
     * @returns A disposable which removes only this contribution.
     *
     * @throws An error if the owning activation generation has been
     *   invalidated (failed activation or unload).
     */
    addCommand(id: string, options: CommandRegistry.ICommandOptions): IDisposable;
  }

  /**
   * An options object for unloading a plugin.
   */
  export
  interface IUnloadOptions {
    /**
     * Whether to also unload the active plugins which directly or
     * indirectly consume the services provided by the target plugin.
     *
     * The default is `false`, in which case an active consumer causes the
     * unload to be rejected with all state unchanged.
     */
    cascade?: boolean;
  }

  /**
   * An options object for application startup.
   */
  export
  interface IStartOptions {
    /**
     * The ID of the DOM node to host the application shell.
     *
     * #### Notes
     * If this is not provided, the document body will be the host.
     */
    hostID?: string;

    /**
     * The plugins to activate on startup.
     *
     * #### Notes
     * These will be *in addition* to any `autoStart` plugins.
     */
    startPlugins?: string[];

    /**
     * The plugins to **not** activate on startup.
     *
     * #### Notes
     * This will override `startPlugins` and any `autoStart` plugins.
     */
    ignorePlugins?: string[];
  }
}


/**
 * The namespace for the module implementation details.
 */
namespace Private {
  /**
   * An object which holds the full application state for a plugin.
   */
  export
  interface IPluginData {
    /**
     * The human readable id of the plugin.
     */
    readonly id: string;

    /**
     * Whether the plugin should be activated on application start.
     */
    readonly autoStart: boolean;

    /**
     * The types of required services for the plugin, or `[]`.
     */
    readonly requires: Token<any>[];

    /**
     * The types of optional services for the the plugin, or `[]`.
     */
    readonly optional: Token<any>[];

    /**
     * The type of service provided by the plugin, or `null`.
     */
    readonly provides: Token<any> | null;

    /**
     * The function which activates the plugin.
     */
    readonly activate: (app: any, ...args: any[]) => any;

    /**
     * The function which deactivates the plugin when it is unloaded,
     * or `null` if the plugin does not define one.
     */
    readonly deactivate: ((app: any) => void | Promise<void>) | null;

    /**
     * Whether the plugin has been activated.
     */
    activated: boolean;

    /**
     * The resolved service for the plugin, or `null`.
     */
    service: any | null;

    /**
     * The pending resolver promise, or `null`.
     */
    promise: Promise<void> | null;

    /**
     * The provider plugin ids whose services were actually obtained
     * during the most recent successful activation.
     */
    dependencies: string[];

    /**
     * The activation generation for the current or most recent attempt,
     * or `null` when the plugin is not activating and is not active.
     */
    generation: IActivationGeneration | null;
  }

  /**
   * One activation attempt of a plugin.
   *
   * #### Notes
   * A new generation is created for every activation attempt. Command
   * contributions registered through the plugin's command scope carry
   * this generation as their owner. When the attempt fails or the plugin
   * is unloaded, the generation is marked dead and its contribution
   * disposables are revoked; scopes bound to it can no longer add
   * commands. A retry creates a fresh generation.
   */
  export
  interface IActivationGeneration {
    /**
     * The id of the owning plugin.
     */
    readonly pluginId: string;

    /**
     * Whether the generation may still own new contributions.
     */
    alive: boolean;

    /**
     * Disposables for every command contribution registered during
     * this generation.
     */
    readonly contributions: DisposableSet;

    /**
     * The stable scope handle for this generation, created lazily.
     */
    scope: Application.ICommandScope | null;
  }

  /**
   * A command scope bound to a single activation generation.
   */
  export
  class PluginCommandScope implements Application.ICommandScope {
    /**
     * Construct a new plugin command scope.
     *
     * @param commands - The application command registry.
     *
     * @param generation - The activation generation owning the scope.
     */
    constructor(
      private readonly _commands: CommandRegistry,
      private readonly _generation: IActivationGeneration
    ) { }

    /**
     * Add a layered command contribution owned by the generation.
     */
    addCommand(id: string, options: CommandRegistry.ICommandOptions): IDisposable {
      if (!this._generation.alive) {
        throw new Error(
          `Command scope for plugin '${this._generation.pluginId}' is no longer valid.`
        );
      }
      let disposable = this._commands.addCommandLayer(id, options, this._generation);
      this._generation.contributions.add(disposable);
      return disposable;
    }
  }

  /**
   * A type alias for a mapping of plugin id to plugin data.
   */
  export
  type PluginMap = { [id: string]: IPluginData };

  /**
   * A type alias for a mapping of service token to plugin id.
   */
  export
  type ServiceMap = Map<Token<any>, string>;

  /**
   * Create a new plugin map.
   */
  export
  function createPluginMap(): PluginMap {
    return Object.create(null);
  }

  /**
   * Create a new service map.
   */
  export
  function createServiceMap(): ServiceMap {
    return new Map<Token<any>, string>();
  }

  /**
   * Create a normalized plugin data object for the given plugin.
   */
  export
  function createPluginData(plugin: IPlugin<any, any>): IPluginData {
    return {
      id: plugin.id,
      service: null,
      promise: null,
      activated: false,
      dependencies: [],
      generation: null,
      activate: plugin.activate,
      deactivate: plugin.deactivate || null,
      provides: plugin.provides || null,
      autoStart: plugin.autoStart || false,
      requires: plugin.requires ? plugin.requires.slice() : [],
      optional: plugin.optional ? plugin.optional.slice() : []
    };
  }

  /**
   * Create a fresh activation generation for a plugin id.
   */
  export
  function createGeneration(pluginId: string): IActivationGeneration {
    return {
      pluginId,
      alive: true,
      contributions: new DisposableSet(),
      scope: null
    };
  }

  /**
   * Test whether any plugin currently has an activation in flight.
   */
  export
  function hasActivationInFlight(pluginMap: PluginMap): boolean {
    for (let id in pluginMap) {
      if (pluginMap[id].promise) {
        return true;
      }
    }
    return false;
  }

  /**
   * The result of planning an unload.
   */
  export
  type UnloadPlan = { order: string[] } | { error: Error };

  /**
   * Plan the cleanup set and deterministic cleanup order for an unload.
   *
   * @param pluginMap - The current plugin map.
   *
   * @param targetId - The plugin requested for unloading.
   *
   * @param cascade - Whether active consumers should be included.
   *
   * @returns An `order` array in consumer-before-provider cleanup order,
   *   or an `error` when `cascade` is false and active consumers exist.
   *
   * #### Notes
   * Edges come from the dependency identities recorded at successful
   * activation, never from the current service token map, so a later
   * provider registered for the same token cannot rewrite them.
   *
   * The order is a topological ordering of the consumer-to-provider
   * graph restricted to the cleanup set; when several plugins are ready
   * at the same step, the lexicographically smallest id is chosen. Each
   * node appears exactly once (diamond graphs are handled by the closure
   * and Kahn traversal).
   */
  export
  function planUnload(pluginMap: PluginMap, targetId: string, cascade: boolean): UnloadPlan {
    // Build the reverse dependency graph: provider id -> active consumers.
    let reverse = new Map<string, Set<string>>();
    for (let id in pluginMap) {
      let data = pluginMap[id];
      if (!data.activated) {
        continue;
      }
      for (let providerId of data.dependencies) {
        let consumers = reverse.get(providerId);
        if (!consumers) {
          consumers = new Set<string>();
          reverse.set(providerId, consumers);
        }
        consumers.add(id);
      }
    }

    // Compute the transitive closure of active consumers of the target.
    let inSet = new Set<string>([targetId]);
    let stack: string[] = [targetId];
    while (stack.length > 0) {
      let current = stack.pop()!;
      let consumers = reverse.get(current);
      if (!consumers) {
        continue;
      }
      consumers.forEach(consumer => {
        if (!inSet.has(consumer)) {
          inSet.add(consumer);
          stack.push(consumer);
        }
      });
    }

    let consumers = Array.from(inSet).filter(id => id !== targetId).sort();
    if (!cascade && consumers.length > 0) {
      return {
        error: new Error(
          `Plugin '${targetId}' cannot be unloaded because it is still consumed ` +
          `by active plugin(s): ${consumers.join(', ')}.`
        )
      };
    }

    // Build the forward graph restricted to the cleanup set and the
    // per-node indegree for the consumer -> provider ordering.
    let indegree = new Map<string, number>();
    let providers = new Map<string, Set<string>>();
    inSet.forEach(id => {
      indegree.set(id, 0);
      providers.set(id, new Set<string>());
    });
    inSet.forEach(consumerId => {
      let data = pluginMap[consumerId];
      for (let providerId of data.dependencies) {
        if (inSet.has(providerId)) {
          providers.get(consumerId)!.add(providerId);
          indegree.set(providerId, (indegree.get(providerId) || 0) + 1);
        }
      }
    });

    // Kahn's algorithm with lexicographic tie-breaking among ready nodes.
    let order: string[] = [];
    let ready: string[] = [];
    indegree.forEach((degree, id) => {
      if (degree === 0) {
        ready.push(id);
      }
    });
    while (ready.length > 0) {
      ready.sort();
      let next = ready.shift()!;
      order.push(next);
      providers.get(next)!.forEach(providerId => {
        let degree = (indegree.get(providerId) || 0) - 1;
        indegree.set(providerId, degree);
        if (degree === 0) {
          ready.push(providerId);
        }
      });
    }

    // The registration-time cycle check prevents cycles; this fallback
    // keeps every node in the result if an unexpected cycle appears.
    if (order.length !== inSet.size) {
      let remaining = Array.from(inSet).filter(id => order.indexOf(id) === -1).sort();
      order = order.concat(remaining);
    }
    return { order };
  }

  /**
   * Ensure no cycle is present in the plugin resolution graph.
   *
   * If a cycle is detected, an error will be thrown.
   */
  export
  function ensureNoCycle(data: IPluginData, pluginMap: PluginMap, serviceMap: ServiceMap): void {
    let dependencies = data.requires.concat(data.optional);
    // Bail early if there cannot be a cycle.
    if (!data.provides || dependencies.length === 0) {
      return;
    }

    // Setup a stack to trace service resolution.
    let trace = [data.id];

    // Throw an exception if a cycle is present.
    if (dependencies.some(visit)) {
      throw new Error(`Cycle detected: ${trace.join(' -> ')}.`);
    }

    function visit(token: Token<any>): boolean {
      if (token === data.provides) {
        return true;
      }
      let id = serviceMap.get(token);
      if (!id) {
        return false;
      }
      let other = pluginMap[id];
      let otherDependencies = other.requires.concat(other.optional);
      if (otherDependencies.length === 0) {
        return false;
      }
      trace.push(id);
      if (otherDependencies.some(visit)) {
        return true;
      }
      trace.pop();
      return false;
    }
  }

  /**
   * Collect the IDs of the plugins to activate on startup.
   */
  export
  function collectStartupPlugins(pluginMap: PluginMap, options: Application.IStartOptions): string[] {
    // Create a map to hold the plugin IDs.
    let resultMap: { [id: string]: boolean } = Object.create(null);

    // Collect the auto-start plugins.
    for (let id in pluginMap) {
      if (pluginMap[id].autoStart) {
        resultMap[id] = true;
      }
    }

    // Add the startup plugins.
    if (options.startPlugins) {
      for (let id of options.startPlugins) {
        resultMap[id] = true;
      }
    }

    // Remove the ignored plugins.
    if (options.ignorePlugins) {
      for (let id of options.ignorePlugins) {
        delete resultMap[id];
      }
    }

    // Return the final startup plugins.
    return Object.keys(resultMap);
  }
}
