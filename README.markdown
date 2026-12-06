# Architect

Architect is a simple but powerful structure for Node.js applications. Using Architect,
you set up a simple configuration and tell Architect which plugins you want to load. Each
plugin registers itself with Architect, so other plugins can use its functions. Plugins can
be maintained as NPM packages so they can be dropped in to other Architect apps.

## Plugin Interface

```js
// auth.js

/* All plugins must export this public signature.
 * @options is the hash of options the user passes in when creating an instance
 * of the plugin.
 * @imports is a hash of all services this plugin consumes.
 * @register is the callback to be called when the plugin is done initializing.
 */
module.exports = function setup(options, imports, register) {

  // "database" was a service this plugin consumes
  var db = imports.database;

  register(null, {
    // "auth" is a service this plugin provides
    auth: {
      users: function (callback) {
        db.keys(callback);
      },
      authenticate: function (username, password, callback) {
        db.get(username, function (user) {
          if (!(user && user.password === password)) {
            return callback();
          }
          callback(user);
        });
      }
    }
  });
};
```

Each plugin is a node module complete with a package.json file.  It need not
actually be in npm, it can be a simple folder in the code tree.

```json
{
    "name": "auth",
    "version": "0.0.1",
    "main": "auth.js",
    "private": true,
    "plugin": {
        "consumes": ["database"],
        "provides": ["auth"]
    }
}
```

## Config Format

The `loadConfig` function below can read an architect config file.  This file can be either JSON or JS (or anything that node's require can read).

The sample calculator app has a config like this:

```js
module.exports = [
  { packagePath: "architect-http", port: 8080 },
  { packagePath: "architect-http-static", root: "www" },
  "./plugins/calculator",
  "./plugins/db",
  "./plugins/auth"
]
```

Notice that the config is a list of plugin config options.  If the only option in the config is `packagePath`, then a string can be used in place of the object.  If you want to pass other options to the plugin when it's being created, you can put arbitrary properties here.

The `plugin` section in each plugin's package.json is also merged in as a prototype to the main config.  This is where `provides` and `consumes` properties are usually set.

## Grouped configuration (composable extensions)

An entry may also be a group node that bundles plugins and nested groups behind
explicit ports.  This lets the same plugin package and local service names be
installed more than once in one application.

```js
module.exports = [
  {
    group: "west",                                  // unique name at this level
    imports: { log: "hub" },                        // local name -> parent name
    exports: { westCache: "cache", westDb: "database" }, // parent name -> local name
    plugins: [ "./plugins/db", "./plugins/cache" ]  // may contain more group nodes
  },
  {
    group: "east",
    exports: { eastCache: "cache" },
    plugins: [ "./plugins/db", "./plugins/cache" ]
  }
]
```

- `group` must start with a letter and contain only letters, digits, `_` or `-`.
- A group only sees its own direct plugins, its direct child groups' exports and
  its explicit `imports`; it cannot reach parent, sibling or other-group private
  services, and even `hub` is only available through an explicit import.
- Plugin code is unchanged: imports arrive and `provides` are returned under the
  plugin's original local names.  Every leaf receives `options.scopePath`, the
  array of group names from the root to that leaf (`[]` for root-level plugins).
  The resolved `packagePath` still points at the real module.
- A service can be exported through several levels or under several aliases; the
  aliases are the same object and the plugin's setup runs only once.
- Duplicate local names, unresolvable ports, alias-only forwarding cycles and
  real leaf dependency cycles are rejected before any setup runs, naming the
  group path and service involved.  Startup order follows the real leaf
  dependencies rather than treating a group as one node.
- Only root-level public names appear on `app.services`, `getService` and the
  `service` event.  The `plugin` event still fires for each real leaf plugin and
  its config carries `scopePath`; `pluginToPackage` and `packages` expose public
  aliases (with `scopePath`) rather than private names.
- `loadAdditionalPlugins` accepts group nodes as well.  A new group can import a
  service the running application already publishes, but cannot read an existing
  group's private services; duplicate root group names or public service names
  are rejected before setup and leave the running app usable.

## Architect main API

The architect module exposes two functions as it's main API.

### createApp(config, [callback])

This function starts an architect config.  The return value is an `Architect` instance.  The optional callback will listen for both "error" and "ready" on the app object and report on which one happens first.

### loadConfig(configPath)

This is a sync function that loads a config file and parses all the plugins into a proper config object for use with `createApp`.  While this uses sync I/O all steps along the way are memoized and I/O only occurs on the first invocation.  It's safe to call this in an event loop provided a small set of configPaths are used.

## Class: Architect

Inherits from `EventEmitter`.

The `createApp` function returns an instance of `Architect`.

### Event: "service" (name, service)

When a new service is registered, this event is emitted on the app.  Name is the short name for the service, and service is the actual object with functions.

### Event: "plugin" (plugin)

When a plugin registers, this event is emitted.

### Event: "ready" (app)

When all plugins are done, the "ready" event is emitted.  The value is the Architect instance itself.

