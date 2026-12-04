( // Module boilerplate to support node.js and AMD.
  (typeof module !== "undefined" && function (m) { module.exports = m(require('events')); }) ||
  (typeof define === "function" && function (m) { define(["events"], m); })
)(function (events) {
"use strict";
var EventEmitter = events.EventEmitter;

var exports = {};

var DEBUG = typeof location != "undefined" && location.href.match(/debug=[123]/) ? true : false;

// Only define Node-style usage using sync I/O if in node.
if (typeof module === "object") (function () {
    var dirname = require('path').dirname;
    var resolve = require('path').resolve;
    var existsSync = require('fs').existsSync || require('path').existsSync;
    var realpathSync = require('fs').realpathSync;
    var exists = require('fs').exists || require('path').exists;
    var realpath = require('fs').realpath;
    var packagePathCache = {};
    var basePath;

    exports.loadConfig = loadConfig;
    exports.resolveConfig = resolveConfig;

    // This is assumed to be used at startup and uses sync I/O as well as can
    // throw exceptions.  It loads and parses a config file.
    function loadConfig(configPath, callback) {
      var config = require(configPath);
      var base = dirname(configPath);

      return resolveConfig(config, base, callback);
    }

    function resolveConfig(config, base, callback) {
        if(typeof base === 'function') {
          // probably being called from loadAdditionalConfig, use saved base
          callback = base;
          base = basePath;
        } else {
          basePath = base;
        }

        if (!callback)
            return resolveConfigSync(config, base);
        else
            resolveConfigAsync(config, base, callback);
    }

    function resolveConfigSync(config, base) {
        resolveNodesSync(config, base);
        return config;
    }

    function resolveNodesSync(nodes, base) {
        nodes.forEach(function (plugin, index) {
            // Shortcut where string is used for plugin without any options.
            if (typeof plugin === "string") {
                plugin = nodes[index] = { packagePath: plugin };
            }

            // A group is a composition node, not a plugin.  Only its leaves
            // need to be resolved.
            if (isGroupConfig(plugin)) {
                if (Array.isArray(plugin.plugins)) {
                    resolveNodesSync(plugin.plugins, base);
                }
                return;
            }

            // The plugin is a package on the disk.  We need to load it.
            if (plugin.hasOwnProperty("packagePath") && !plugin.hasOwnProperty("setup")) {
                var defaults = resolveModuleSync(base, plugin.packagePath);
                Object.keys(defaults).forEach(function (key) {
                    if (!plugin.hasOwnProperty(key)) {
                        plugin[key] = defaults[key];
                    }
                });
                plugin.packagePath = defaults.packagePath;
                plugin.setup = require(plugin.packagePath);
            }
        });
    }

    function resolveConfigAsync(config, base, callback) {
        resolveNodesAsync(config, base, function (err) {
            if (err) return callback(err);
            callback(null, config);
        });
    }

    function resolveNodesAsync(nodes, base, callback) {
        function resolveNext(i) {
            if (i >= nodes.length) {
                return callback(null, nodes);
            }

            var plugin = nodes[i];

            // Shortcut where string is used for plugin without any options.
            if (typeof plugin === "string") {
                plugin = nodes[i] = { packagePath: plugin };
            }

            // A group is a composition node, not a plugin.  Only its leaves
            // need to be resolved.
            if (isGroupConfig(plugin)) {
                if (!Array.isArray(plugin.plugins)) {
                    return resolveNext(++i);
                }
                return resolveNodesAsync(plugin.plugins, base, function (err) {
                    if (err) return callback(err);
                    return resolveNext(++i);
                });
            }

            // The plugin is a package on the disk.  We need to load it.
            if (plugin.hasOwnProperty("packagePath") && !plugin.hasOwnProperty("setup")) {
                resolveModule(base, plugin.packagePath, function(err, defaults) {
                    if (err) return callback(err);

                    Object.keys(defaults).forEach(function (key) {
                        if (!plugin.hasOwnProperty(key)) {
                            plugin[key] = defaults[key];
                        }
                    });
                    plugin.packagePath = defaults.packagePath;
                    try {
                        plugin.setup = require(plugin.packagePath);
                    } catch(e) {
                        return callback(e);
                    }

                    return resolveNext(++i);
                });
                return;
            }

            return resolveNext(++i);
        }

        resolveNext(0);
    }

    // Loads a module, getting metadata from either it's package.json or export
    // object.
    function resolveModuleSync(base, modulePath) {
        var packagePath;
        try {
            packagePath = resolvePackageSync(base, modulePath + "/package.json");
        }
        catch (err) {
            if (err.code !== "ENOENT") throw err;
        }
        var metadata = packagePath && require(packagePath).plugin || {};
        if (packagePath) {
            modulePath = dirname(packagePath);
        } else {
            modulePath = resolvePackageSync(base, modulePath);
        }
        var module = require(modulePath);
        metadata.provides = metadata.provides || module.provides || [];
        metadata.consumes = metadata.consumes || module.consumes || [];
        metadata.packagePath = modulePath;
        return metadata;
    }

    // Loads a module, getting metadata from either it's package.json or export
    // object.
    function resolveModule(base, modulePath, callback) {
        resolvePackage(base, modulePath + "/package.json", function(err, packagePath) {
            //if (err && err.code !== "ENOENT") return callback(err);

            var metadata = {};
            if (!err) {
                try {
                    metadata = packagePath && require(packagePath).plugin || {};
                } catch(e) {
                    return callback(e);
                }
            }

            (function(next) {
                if (err) {
                    //@todo Fabian what is a better way?
                    resolvePackage(base, modulePath + ".js", next);
                }
                else if (packagePath) {
                    next(null, dirname(packagePath));
                } 
                else {
                    resolvePackage(base, modulePath, next);
                }
            })(function(err, modulePath) {
                if (err) return callback(err);

                var module;
                try {
                    module = require(modulePath);
                } catch(e) {
                    return callback(e);
                }

                metadata.provides = metadata.provides || module.provides || [];
                metadata.consumes = metadata.consumes || module.consumes || [];
                metadata.packagePath = modulePath;
                callback(null, metadata);
            });
        });
    }

    // Node style package resolving so that plugins' package.json can be found relative to the config file
    // It's not the full node require system algorithm, but it's the 99% case
    // This throws, make sure to wrap in try..catch
    function resolvePackageSync(base, packagePath) {
        var originalBase = base;
        if (!(base in packagePathCache)) {
            packagePathCache[base] = {};
        }
        var cache = packagePathCache[base];
        if (packagePath in cache) {
            return cache[packagePath];
        }
        var newPath;
        if (packagePath[0] === "." || packagePath[0] === "/") {
            newPath = resolve(base, packagePath);
            if (!existsSync(newPath)) {
                newPath = newPath + ".js";
            }
            if (existsSync(newPath)) {
                newPath = realpathSync(newPath);
                cache[packagePath] = newPath;
                return newPath;
            }
        }
        else {
            while (base) {
                newPath = resolve(base, "node_modules", packagePath);
                if (existsSync(newPath)) {
                    newPath = realpathSync(newPath);
                    cache[packagePath] = newPath;
                    return newPath;
                }
                base = resolve(base, '..');
            }
        }
        var err = new Error("Can't find '" + packagePath + "' relative to '" + originalBase + "'");
        err.code = "ENOENT";
        throw err;
    }

    function resolvePackage(base, packagePath, callback) {
        var originalBase = base;
        if (!packagePathCache.hasOwnProperty(base)) {
            packagePathCache[base] = {};
        }
        var cache = packagePathCache[base];
        if (cache.hasOwnProperty(packagePath)) {
            return callback(null, cache[packagePath]);
        }
        if (packagePath[0] === "." || packagePath[0] === "/") {
            var newPath = resolve(base, packagePath);
            exists(newPath, function(exists) {
                if (exists) {
                    realpath(newPath, function(err, newPath) {
                        if (err) return callback(err);

                        cache[packagePath] = newPath;
                        return callback(null, newPath);
                    });
                } else {
                    var err = new Error("Can't find '" + packagePath + "' relative to '" + originalBase + "'");
                    err.code = "ENOENT";
                    return callback(err);
                }
            });
        }
        else {
            tryNext(base);
        }

        function tryNext(base) {
            if (base == "/") {
                var err = new Error("Can't find '" + packagePath + "' relative to '" + originalBase + "'");
                err.code = "ENOENT";
                return callback(err);
            }

            var newPath = resolve(base, "node_modules", packagePath);
            exists(newPath, function(exists) {
                if (exists) {
                    realpath(newPath, function(err, newPath) {
                        if (err) return callback(err);

                        cache[packagePath] = newPath;
                        return callback(null, newPath);
                    });
                } else {
                    var nextBase = resolve(base, '..');
                    if (nextBase === base)
                        tryNext("/"); // for windows
                    else
                        tryNext(nextBase);
                }
            });
        }
    }


}());

// Otherwise use amd to load modules.
else (function () {
    exports.loadConfig = loadConfig;
    exports.resolveConfig = resolveConfig;

    function loadConfig(path, callback) {
        require([path], function (config) {
            resolveConfig(config, callback);
        });
    }

    function resolveConfig(config, base, callback, errback) {
        if (typeof base == "function")
            return resolveConfig(config, "", arguments[1], arguments[2]);
        
        var paths = [], pluginIndexes = {};
        config.forEach(function (plugin, index) {
            // Shortcut where string is used for plugin without any options.
            if (typeof plugin === "string") {
                plugin = config[index] = { packagePath: plugin };
            }
            // The plugin is a package over the network.  We need to load it.
            if (plugin.hasOwnProperty("packagePath") && !plugin.hasOwnProperty("setup")) {
                paths.push((base || "") + plugin.packagePath);
                pluginIndexes[plugin.packagePath] = index;
            }
        });
        // Mass-Load path-based plugins using amd's require
        require(paths, function () {
            var args = arguments;
            paths.forEach(function (name, i) {
                var module = args[i];
                var plugin = config[pluginIndexes[name]];
                plugin.setup = module;
                plugin.provides = module.provides || plugin.provides || [];
                plugin.consumes = module.consumes || plugin.consumes || [];
            });
            callback(null, config);
        }, errback);
    }
}());

exports.createApp = createApp;
exports.Architect = Architect;

// ---------------------------------------------------------------------------
// Grouped service composition.
//
// A config is a tree.  A plain plugin node is a leaf; a node with a `group`
// field is a scope that owns its own visible service namespace.  Groups can
// contain plugins and further groups, and expose only the names listed in
// `exports` to their parent.  `imports` pulls a name from the parent into the
// group under a local alias.
//
// The tree is analysed in full before any plugin setup runs.  Analysis yields
// real leaf instances plus edges between them; groups are never startup nodes.
// ---------------------------------------------------------------------------

var GROUP_NAME = /^[A-Za-z][A-Za-z0-9_-]*$/;

function isGroupConfig(node) {
    return !!node && typeof node === "object" && !Array.isArray(node) &&
        node.hasOwnProperty("group") &&
        !node.hasOwnProperty("packagePath") &&
        !node.hasOwnProperty("setup");
}

function scopeLabel(path) {
    return path && path.length ? path.join("/") : "<root>";
}

function groupPathError(path, name, message) {
    var err = new Error("Group '" + scopeLabel(path) + "' service '" + name + "': " + message);
    err.code = "EGROUPSERVICE";
    err.groupPath = (path || []).slice();
    err.service = name;
    return err;
}

function conflictError(scope, name) {
    var err = new Error("Service '" + name + "' is declared more than once in group '" +
        scopeLabel(scope.path) + "'");
    err.code = "EGROUPCONFLICT";
    err.groupPath = scope.path.slice();
    err.service = name;
    return err;
}

function countLeafConfigs(nodes, counts) {
    nodes.forEach(function (node) {
        if (isGroupConfig(node)) {
            if (Array.isArray(node.plugins)) countLeafConfigs(node.plugins, counts);
        } else if (node && typeof node === "object") {
            var n = counts.get(node) || 0;
            counts.set(node, n + 1);
        }
    });
}

function validatePluginLeaf(plugin) {
    if (!plugin.hasOwnProperty("setup")) {
        throw new Error("Plugin is missing the setup function " + JSON.stringify(plugin));
    }
    if (!plugin.hasOwnProperty("provides")) {
        throw new Error("Plugin is missing the provides array " + JSON.stringify(plugin));
    }
    if (!plugin.hasOwnProperty("consumes")) {
        throw new Error("Plugin is missing the consumes array " + JSON.stringify(plugin));
    }
    if (!Array.isArray(plugin.provides) || !Array.isArray(plugin.consumes)) {
        throw new Error("Plugin provides and consumes must be arrays " + JSON.stringify(plugin));
    }
}

function normalizeGroupMap(node, field, path) {
    var value = node[field];
    if (value === undefined) return {};
    if (!value || typeof value !== "object" || Array.isArray(value)) {
        throw new Error("Group '" + scopeLabel(path) + "' has an invalid '" + field + "' mapping");
    }
    var map = {};
    Object.keys(value).forEach(function (key) {
        if (typeof value[key] !== "string") {
            throw new Error("Group '" + scopeLabel(path) + "' " + field +
                " entry '" + key + "' must map to a service name");
        }
        map[key] = value[key];
    });
    return map;
}

// Builds the scope tree.  Returns a scope per group, each holding leaf
// instances and direct child scopes in declaration order.
function buildScope(nodes, path, parent, context, indexPrefix) {
    if (!Array.isArray(nodes)) {
        throw new Error("Config for group '" + scopeLabel(path) + "' must be an array");
    }

    var scope = {
        id: (context.uid.scope++),
        path: path,
        parent: parent,
        nodes: nodes,
        entries: [],       // leaf instances and child scopes, in declaration order
        leaves: [],
        children: [],
        groupsByName: {},
        imports: {},
        exports: {},
        descriptors: {},
        resolved: {}
    };

    if (!parent) {
        scope.descriptors.hub = { kind: "hub", name: "hub" };
        // Additional loads can see services the running app exposes, but only
        // those public names (never names private to existing groups).
        if (context.rootLive) {
            Object.keys(context.rootLive).forEach(function (name) {
                scope.descriptors[name] = context.rootLive[name];
            });
        }
    }

    nodes.forEach(function (node, index) {
        if (typeof node === "string") {
            // Same shortcut resolveConfig uses; without resolution there is no
            // setup yet, so this will produce the usual missing-setup error.
            node = { packagePath: node };
        }

        if (isGroupConfig(node)) {
            var name = node.group;
            if (typeof name !== "string" || !GROUP_NAME.test(name)) {
                throw new Error("Invalid group name '" + String(name) + "' in group '" +
                    scopeLabel(path) + "': group names must start with a letter and " +
                    "contain only letters, digits, underscores or hyphens");
            }
            if (scope.groupsByName.hasOwnProperty(name)) {
                throw new Error("Group name '" + name + "' is declared more than once in group '" +
                    scopeLabel(path) + "'");
            }

            var child = buildScope(
                Array.isArray(node.plugins) ? node.plugins : [],
                path.concat([name]), scope, context,
                indexPrefix + "/" + index
            );
            child.imports = normalizeGroupMap(node, "imports", child.path);
            child.exports = normalizeGroupMap(node, "exports", child.path);
            scope.groupsByName[name] = child;
            scope.children.push(child);
            scope.entries.push(child);
            return;
        }

        if (!node || typeof node !== "object") {
            throw new Error("Invalid plugin config " + JSON.stringify(node) +
                " in group '" + scopeLabel(path) + "'");
        }

        validatePluginLeaf(node);

        var pathKey = indexPrefix + "#" + index;
        var options = node;
        if ((context.counts.get(node) || 0) > 1) {
            // The same config object is reused by more than one group.  Give
            // each instance its own options object so scopePath cannot be
            // overwritten by a sibling instance.  packagePath and setup are the
            // original module, not a fabricated clone.
            options = {};
            Object.keys(node).forEach(function (key) {
                options[key] = node[key];
            });
        }
        var instance = {
            id: (context.uid.instance++),
            config: node,
            options: options,
            setup: node.setup,
            packagePath: node.packagePath,
            provides: node.provides.concat(),
            consumes: node.consumes.concat(),
            scope: scope,
            scopePath: path.slice(),
            depEdges: [],
            deps: [],
            publicNames: [],
            publicBindings: {},
            services: {},
            started: false,
            registered: false
        };
        if (context.storeInstance) context.storeInstance(instance);
        options.scopePath = path.slice();
        instance.scope = scope;
        instance.scopePath = path.slice();
        instance.setup = node.setup;
        instance.packagePath = node.packagePath;
        instance.provides = node.provides.concat();
        instance.consumes = node.consumes.concat();

        scope.leaves.push(instance);
        scope.entries.push(instance);
    });

    return scope;
}

function addDescriptor(scope, name, descriptor) {
    if (scope.descriptors.hasOwnProperty(name)) {
        throw conflictError(scope, name);
    }
    scope.descriptors[name] = descriptor;
}

// Registers direct providers, child ports and explicit imports, rejecting any
// name collision inside the scope.
function registerScopeNames(scope) {
    scope.leaves.forEach(function (instance) {
        var seen = {};
        instance.provides.forEach(function (name) {
            if (seen.hasOwnProperty(name)) return;
            seen[name] = true;
            addDescriptor(scope, name, { kind: "leaf", instance: instance, local: name });
        });
    });

    scope.children.forEach(function (child) {
        Object.keys(child.exports).forEach(function (outer) {
            addDescriptor(scope, outer, {
                kind: "port", outer: outer, inner: child.exports[outer],
                child: child
            });
        });
    });

    Object.keys(scope.imports).forEach(function (local) {
        addDescriptor(scope, local, {
            kind: "import", local: local, target: scope.imports[local]
        });
    });

    scope.children.forEach(registerScopeNames);
}

function resolveScopeName(scope, name, stack) {
    if (scope.resolved.hasOwnProperty(name)) {
        return scope.resolved[name];
    }

    var descriptor = scope.descriptors[name];
    if (!descriptor) return null;

    // `stack` guards against forwarding loops that never reach a real provider,
    // so alias chasing always terminates with a group-path error.
    var key = scope.id + ":" + name;
    if (stack.some(function (entry) { return entry.key === key; })) {
        var chain = stack.map(function (entry) {
            return "group '" + scopeLabel(entry.path) + "' service '" + entry.name + "'";
        });
        chain.push("group '" + scopeLabel(scope.path) + "' service '" + name + "'");
        throw groupPathError(scope.path, name,
            "cyclic service port (no real provider): " + chain.join(" -> "));
    }

    var next = stack.concat([{ key: key, path: scope.path, name: name }]);
    var result;

    if (descriptor.kind === "hub") {
        result = { kind: "hub" };
    } else if (descriptor.kind === "leaf") {
        result = { kind: "service", instance: descriptor.instance, local: descriptor.local, scope: scope };
    } else if (descriptor.kind === "live") {
        result = descriptor;
    } else if (descriptor.kind === "port") {
        var inner = resolveScopeName(descriptor.child, descriptor.inner, next);
        if (!inner) {
            throw groupPathError(scope.path, name,
                "export points to unknown service '" + descriptor.inner +
                "' in group '" + scopeLabel(descriptor.child.path) + "'");
        }
        result = inner;
    } else if (descriptor.kind === "import") {
        var target = resolveScopeName(scope.parent, descriptor.target, next);
        if (!target) {
            throw groupPathError(scope.path, name,
                "imports unknown service '" + descriptor.target +
                "' from group '" + scopeLabel(scope.parent ? scope.parent.path : []) + "'");
        }
        result = target;
    }

    scope.resolved[name] = result;
    return result;
}

function resolveAllScopeNames(scope) {
    Object.keys(scope.descriptors).forEach(function (name) {
        resolveScopeName(scope, name, []);
    });
    scope.children.forEach(resolveAllScopeNames);
}

function collectInstances(scope, out) {
    scope.leaves.forEach(function (instance) { out.push(instance); });
    scope.children.forEach(function (child) { collectInstances(child, out); });
}

function resolveConsumes(instance) {
    instance.depEdges = [];
    instance.deps = [];

    instance.consumes.forEach(function (name) {
        var target = instance.scope.resolved.hasOwnProperty(name) ?
            instance.scope.resolved[name] : null;
        if (!target) {
            throw groupPathError(instance.scope.path, name,
                "service consumed by plugin '" + String(instance.packagePath) +
                "' is not visible in this group");
        }
        if (target.kind !== "service") return;
        var already = instance.depEdges.some(function (edge) {
            return edge.target === target.instance;
        });
        if (!already) {
            instance.depEdges.push({ target: target.instance, service: name });
            instance.deps.push(target.instance);
        }
    });
}

function pluginLabel(instance) {
    return "group '" + scopeLabel(instance.scopePath) + "' plugin '" +
        String(instance.packagePath) + "'";
}

function findDependencyCycle(subset) {
    var inSubset = new Set(subset);
    var state = new Map();
    var path = [];

    function visit(instance) {
        state.set(instance, 1);
        path.push(instance);
        for (var i = 0; i < instance.depEdges.length; i++) {
            var edge = instance.depEdges[i];
            if (!inSubset.has(edge.target)) continue;
            if (state.get(edge.target) === 1) {
                var start = path.indexOf(edge.target);
                var cycle = path.slice(start);
                var parts = [];
                for (var j = 0; j < cycle.length; j++) {
                    var from = cycle[j];
                    var to = cycle[(j + 1) % cycle.length];
                    var service = null;
                    from.depEdges.some(function (e) {
                        if (e.target === to) { service = e.service; return true; }
                        return false;
                    });
                    parts.push(pluginLabel(from) + (service ?
                        " consumes '" + service + "'" : ""));
                }
                parts.push(pluginLabel(cycle[0]));
                return parts.join(" -> ");
            }
            if (!state.has(edge.target)) {
                var found = visit(edge.target);
                if (found) return found;
            }
        }
        path.pop();
        state.set(instance, 2);
        return null;
    }

    for (var i = 0; i < subset.length; i++) {
        if (!state.has(subset[i])) {
            var cycle = visit(subset[i]);
            if (cycle) return cycle;
        }
    }
    return null;
}

// Stable topological order over real leaf instances.  Edges to instances
// outside `subset` (already running plugins) are treated as satisfied.
function orderInstances(subset) {
    var inSubset = new Set(subset);
    var index = new Map();
    subset.forEach(function (instance, i) { index.set(instance, i); });

    var indegree = new Map();
    subset.forEach(function (instance) { indegree.set(instance, 0); });
    subset.forEach(function (instance) {
        instance.depEdges.forEach(function (edge) {
            if (!inSubset.has(edge.target)) return;
            indegree.set(instance, indegree.get(instance) + 1);
        });
    });

    var ready = subset.filter(function (instance) {
        return indegree.get(instance) === 0;
    });
    var sorted = [];

    while (ready.length) {
        var best = 0;
        for (var i = 1; i < ready.length; i++) {
            if (index.get(ready[i]) < index.get(ready[best])) best = i;
        }
        var instance = ready.splice(best, 1)[0];
        sorted.push(instance);
        subset.forEach(function (candidate) {
            candidate.depEdges.forEach(function (edge) {
                if (edge.target !== instance) return;
                var value = indegree.get(candidate) - 1;
                indegree.set(candidate, value);
                if (value === 0) ready.push(candidate);
            });
        });
    }

    if (sorted.length !== subset.length) {
        var cycle = findDependencyCycle(subset.filter(function (instance) {
            return sorted.indexOf(instance) === -1;
        }));
        var err = new Error("Config contains cyclic dependencies" +
            (cycle ? ": " + cycle : ""));
        err.code = "EGROUPCYCLE";
        throw err;
    }

    return sorted;
}

function collectPublicBindings(root) {
    var bindings = {};
    Object.keys(root.resolved).forEach(function (name) {
        var target = root.resolved[name];
        if (!target || target.kind !== "service") return;
        // Ports and imports can alias an already-running service from a
        // previous additional load.
        var instance = target.instance;
        var local = target.local;
        var registered = instance.registered;
        bindings[name] = {
            instance: instance,
            local: local,
            serviceName: name,
            registered: registered
        };
    });
    return bindings;
}

function analyzeConfig(nodes, context) {
    context.counts = new Map();
    countLeafConfigs(nodes, context.counts);
    if (!context.uid) context.uid = { scope: 0, instance: 0 };

    var root = buildScope(nodes, [], null, context, "");
    registerScopeNames(root);
    resolveAllScopeNames(root);

    var instances = [];
    collectInstances(root, instances);
    instances.forEach(resolveConsumes);
    orderInstances(instances);

    return {
        root: root,
        instances: instances,
        bindings: collectPublicBindings(root)
    };
}

// Kept for callers of the old helper: returns the ordered leaf options.
function checkConfig(config) {
    var analysis = analyzeConfig(config, {
        counts: new Map(),
        uid: { scope: 0, instance: 0 }
    });
    return orderInstances(analysis.instances).map(function (instance) {
        return instance.options;
    });
}

function Architect(config) {
    var app = this;
    app.config = config;
    app.packages = {};
    app.pluginToPackage = {};

    var isAdditionalMode = false;
    var services = app.services = {
        hub: {
            on: function (name, callback) {
                app.on(name, callback);
            }
        }
    };

    var queue = new Set();
    var pending = [];
    var running = 0;
    var pumping = false;
    var pumpRequested = false;
    var ready = false;
    var busy = false;
    var destroyed = false;
    var destructors = [];

    // One analysis context per app so the config tree, its imports/exports
    // maps, and already-analysed instances are never mutated by a later run.
    var uid = { scope: 0, instance: 0 };
    var analysis = analyzeConfig(config, { counts: new Map(), uid: uid });
    var bindings = analysis.bindings;
    var knownPublicNames = new Set(Object.keys(bindings));
    var knownRootGroups = new Set();
    analysis.root.children.forEach(function (child) {
        knownRootGroups.add(child.path[child.path.length - 1]);
    });

    var publicInstances = {};
    var instanceLocals = {};
    Object.keys(bindings).forEach(function (name) {
        attachPublicBinding(bindings[name]);
    });

    function attachPublicBinding(binding) {
        publicInstances[binding.serviceName] = binding.instance;
        instanceLocals[binding.serviceName] = binding.local;
        binding.instance.publicBindings[binding.serviceName] = binding.local;
    }

    function packageNameFor(instance) {
        var m = /^plugins\/([^\/]+)|\/plugins\/[^\/]+\/([^\/]+)/.exec(instance.packagePath);
        return (m && (m[1] || m[2])) || instance.packagePath;
    }

    function exposePublic(name, instance, value) {
        services[name] = value;
        var packageName = packageNameFor(instance);
        if (!app.packages[packageName]) app.packages[packageName] = [];
        app.pluginToPackage[name] = {
            path: instance.packagePath,
            package: packageName,
            version: instance.options.version,
            isAdditionalMode: isAdditionalMode,
            scopePath: instance.scopePath.slice()
        };
        if (app.packages[packageName].indexOf(name) === -1) {
            app.packages[packageName].push(name);
        }
        app.emit("service", name, value, instance.options);
    }

    function valueFor(instance, name) {
        var target = instance.scope.resolved.hasOwnProperty(name) ?
            instance.scope.resolved[name] : null;
        if (!target) return undefined;
        if (target.kind === "hub") return services.hub;
        if (target.kind === "service" || target.kind === "live") {
            return target.instance.services[target.local];
        }
        return undefined;
    }

    function canStart(instance) {
        return instance.deps.every(function (dep) {
            return dep.registered;
        });
    }

    function reorder() {
        pending = orderInstances(Array.from(queue));
    }

    function enqueue(instances) {
        instances.forEach(function (instance) { queue.add(instance); });
        busy = true;
        reorder();
        schedulePump();
    }

    function schedulePump() {
        if (pumping) {
            pumpRequested = true;
            return;
        }
        pump();
    }

    function pump() {
        if (destroyed) return;
        if (pumping) {
            pumpRequested = true;
            return;
        }
        pumping = true;
        do {
            pumpRequested = false;
            while (running === 0) {
                var next = null;
                for (var i = 0; i < pending.length; i++) {
                    var candidate = pending[i];
                    if (!queue.has(candidate) || candidate.started) continue;
                    if (canStart(candidate)) { next = candidate; break; }
                }
                if (!next) break;
                startInstance(next);
            }
        } while (pumpRequested);
        pumping = false;
        maybeReady();
    }

    function maybeReady() {
        if (destroyed || !busy) return;
        if (running > 0 || queue.size > 0) return;
        busy = false;
        ready = true;
        app.emit(isAdditionalMode ? "ready-additional" : "ready", app);
    }

    function startInstance(instance) {
        instance.started = true;
        queue.delete(instance);
        running++;

        var imports = {};
        instance.consumes.forEach(function (name) {
            imports[name] = valueFor(instance, name);
        });

        var packageName = packageNameFor(instance);
        if (!app.packages[packageName]) app.packages[packageName] = [];

        var called = false;

        try {
            instance.setup(instance.options, imports, register);
        } catch (e) {
            running--;
            e.plugin = instance.options;
            app.emit("error", e);
            throw e;
        }

        function register(err, provided) {
            if (called) return;
            called = true;
            instance.registered = true;
            running--;

            if (err) {
                app.emit("error", err);
                return pump();
            }

            var failed = false;
            instance.provides.forEach(function (name) {
                if (!provided || !provided.hasOwnProperty(name)) {
                    failed = true;
                    var error = new Error("Plugin failed to provide " + name +
                        " service. " + JSON.stringify(instance.options));
                    error.plugin = instance.options;
                    return app.emit("error", error);
                }
                instance.services[name] = provided[name];
            });

            if (!failed) {
                Object.keys(instance.publicBindings).forEach(function (publicName) {
                    var local = instance.publicBindings[publicName];
                    if (!provided.hasOwnProperty(local)) return;
                    if (services.hasOwnProperty(publicName)) return;
                    exposePublic(publicName, instance, provided[local]);
                });

                if (provided && provided.hasOwnProperty("onDestroy"))
                    destructors.push(provided.onDestroy);
            }

            app.emit("plugin", instance.options);
            pump();
        }
    }

    // Merges an already-resolved additional config into the running app.
    // Existing public names are visible; names private to existing groups are
    // not.
    function addAdditional(resolved) {
        var live = {};
        Object.keys(bindings).forEach(function (name) {
            var binding = bindings[name];
            if (!services.hasOwnProperty(name)) return;
            if (!binding.instance.registered) return;
            live[name] = {
                kind: "live",
                instance: binding.instance,
                local: binding.local
            };
        });

        var extra;
        try {
            extra = analyzeConfig(resolved, { counts: new Map(), uid: uid, rootLive: live });
        } catch (e) {
            throw e;
        }

        extra.root.children.forEach(function (child) {
            var name = child.path[child.path.length - 1];
            if (knownRootGroups.has(name)) {
                throw new Error("Group '" + name + "' already exists in the root scope");
            }
        });

        var newBindings = {};
        Object.keys(extra.root.descriptors).forEach(function (name) {
            if (name === "hub") return;
            var descriptor = extra.root.descriptors[name];
            // Names injected from the running app are already public and are
            // not exports of this config.  A config-declared name that collides
            // with one is caught by registerScopeNames with a conflict error.
            if (descriptor.kind === "live") return;
            var target = extra.root.resolved[name];
            if (!target) {
                throw groupPathError([], name, "export has no real provider");
            }
            if (target.kind === "service" || target.kind === "live") {
                newBindings[name] = {
                    instance: target.instance,
                    local: target.local,
                    serviceName: name,
                    registered: target.instance.registered
                };
            } else if (target.kind === "hub") {
                throw groupPathError([], name, "cannot export the hub");
            }
        });

        Object.keys(newBindings).forEach(function (name) {
            if (knownPublicNames.has(name) || services.hasOwnProperty(name)) {
                throw new Error("Service '" + name + "' already exists in architect app");
            }
        });

        // Only commit bookkeeping after every check has passed.
        extra.root.children.forEach(function (child) {
            knownRootGroups.add(child.path[child.path.length - 1]);
        });
        Object.keys(newBindings).forEach(function (name) {
            knownPublicNames.add(name);
            bindings[name] = newBindings[name];
            attachPublicBinding(newBindings[name]);
        });

        Object.keys(newBindings).forEach(function (name) {
            var binding = newBindings[name];
            if (extra.instances.indexOf(binding.instance) !== -1) return;
            // Alias onto an already-running service.
            if (binding.instance.registered &&
                binding.instance.services.hasOwnProperty(binding.local) &&
                !services.hasOwnProperty(name)) {
                exposePublic(name, binding.instance,
                    binding.instance.services[binding.local]);
            }
        });

        enqueue(extra.instances);
    }

    // Give createApp some time to subscribe to our "ready" event
    (typeof process === "object" ? process.nextTick : setTimeout)(function () {
        enqueue(analysis.instances);
    });

    this.loadAdditionalPlugins = function(additionalConfig, callback) {
        exports.resolveConfig(additionalConfig, function (err, resolved) {
            if (err) return callback(err);

            function startAdditional() {
                if (destroyed) return;
                isAdditionalMode = true;
                function onReadyAdditional() {
                    callback(null, app);
                }
                // Attach before enqueueing: a fully synchronous plugin can
                // finish the additional load before addAdditional returns.
                app.once("ready-additional", onReadyAdditional);
                try {
                    addAdditional(resolved);
                } catch (e) {
                    app.removeListener("ready-additional", onReadyAdditional);
                    return callback(e);
                }
            }

            if (ready) {
                startAdditional();
            } else {
                app.once("ready", startAdditional);
            }
        });
    }

    this.destroy = function() {
        destroyed = true;
        destructors.forEach(function(destroy) {
            destroy();
        });
        destructors = [];
    };
}

Architect.prototype = Object.create(EventEmitter.prototype, {constructor:{value:Architect}});

Architect.prototype.getService = function(name) {
    if (!this.services[name]) {
        throw new Error("Service '" + name + "' not found in architect app!");
    }
    return this.services[name];
};

// Returns an event emitter that represents the app.  It can emit events.
// event: ("service" name, service) emitted when a service is ready to be consumed.
// event: ("plugin", plugin) emitted when a plugin registers.
// event: ("ready", app) emitted when all plugins are ready.
// event: ("error", err) emitted when something goes wrong.
// app.services - a hash of all the services in this app
// app.config - the plugin config that was passed in.
function createApp(config, callback) {
    var app;
    try {
        app = new Architect(config);
    } catch(err) {
        if (!callback) throw err;
        return callback(err, app);
    }
    if (callback) {
        app.on("error", done);
        app.on("ready", onReady);
    }
    return app;

    function onReady(app) {
        done();
    }

    function done(err) {
        if (err) {
            app.destroy();
        }
        app.removeListener("error", done);
        app.removeListener("ready", onReady);
        callback(err, app);
    }

    return app;
}

return exports;

});
