( // Module boilerplate to support node.js and AMD.
  (typeof module !== "undefined" && function (m) { module.exports = m(require('events')); }) ||
  (typeof define === "function" && function (m) { define(["events"], m); })
)(function (events) {
"use strict";
var EventEmitter = events.EventEmitter;

var exports = {};

var DEBUG = typeof location != "undefined" && location.href.match(/debug=[123]/) ? true : false;

// Group nodes are plugin-array entries of the shape
// {group:'name', imports:{local:'parentName'}, exports:{parentName:'local'}, plugins:[...]}
var GROUP_NAME_RE = /^[A-Za-z][A-Za-z0-9_-]*$/;

function isGroupNode(node) {
    return node && typeof node === "object" && typeof node.group === "string";
}

function shallowCopy(obj) {
    var out = {};
    Object.keys(obj).forEach(function (key) { out[key] = obj[key]; });
    return out;
}

function cloneMap(map) {
    var out = {};
    if (map) Object.keys(map).forEach(function (key) { out[key] = map[key]; });
    return out;
}

function scopeLabel(scopePath) {
    return scopePath.length ? scopePath.join(" > ") : "<root>";
}

function groupConfigError(message) {
    var err = new Error(message);
    err.code = "ARCHITECT_GROUP_CONFIG";
    return err;
}

// True when the config tree contains at least one group node.
function treeHasGroups(nodes) {
    for (var i = 0; i < nodes.length; i++) {
        var node = nodes[i];
        if (isGroupNode(node)) return true;
        if (node && typeof node === "object" && Array.isArray(node.plugins) && treeHasGroups(node.plugins))
            return true;
    }
    return false;
}

// Clone a config tree so the caller's objects are never mutated, and stamp each
// leaf plugin with its scopePath (group names from the root, [] at root level).
function cloneTreeWithScopes(nodes, scopePath) {
    return nodes.map(function (node) {
        if (typeof node === "string") return node;
        if (isGroupNode(node)) {
            return {
                group: node.group,
                imports: cloneMap(node.imports),
                exports: cloneMap(node.exports),
                plugins: cloneTreeWithScopes(Array.isArray(node.plugins) ? node.plugins : [],
                    scopePath.concat(node.group))
            };
        }
        var leaf = shallowCopy(node);
        leaf.scopePath = scopePath.slice();
        return leaf;
    });
}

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
        if (treeHasGroups(config))
            return resolveTreeSync(cloneTreeWithScopes(config, []), base, []);
        return resolveFlatSync(config, base);
    }

    function resolveFlatSync(config, base) {
        config.forEach(function (plugin, index) {
            // Shortcut where string is used for plugin without any options.
            if (typeof plugin === "string") {
                plugin = config[index] = { packagePath: plugin };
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
        return config;
    }

    // Group-aware sync resolution: packagePath is always relative to the base
    // of this resolveConfig call; original config objects are never modified.
    function resolveTreeSync(nodes, base, scopePath) {
        return nodes.map(function (plugin) {
            if (typeof plugin === "string") {
                plugin = { packagePath: plugin };
            }
            if (isGroupNode(plugin)) {
                return {
                    group: plugin.group,
                    imports: cloneMap(plugin.imports),
                    exports: cloneMap(plugin.exports),
                    plugins: resolveTreeSync(Array.isArray(plugin.plugins) ? plugin.plugins : [],
                        base, scopePath.concat(plugin.group))
                };
            }
            var leaf = shallowCopy(plugin);
            leaf.scopePath = scopePath.slice();
            if (leaf.hasOwnProperty("packagePath") && !leaf.hasOwnProperty("setup")) {
                var defaults = resolveModuleSync(base, leaf.packagePath);
                Object.keys(defaults).forEach(function (key) {
                    if (!leaf.hasOwnProperty(key)) leaf[key] = defaults[key];
                });
                leaf.packagePath = defaults.packagePath;
                leaf.setup = require(leaf.packagePath);
            }
            return leaf;
        });
    }

    function resolveConfigAsync(config, base, callback) {
        if (treeHasGroups(config)) {
            var cloned = cloneTreeWithScopes(config, []);
            resolveTreeAsync(cloned, base, [], function (err, resolved) {
                if (err) return callback(err);
                callback(null, resolved);
            });
            return;
        }
        resolveFlatAsync(config, base, callback);
    }

    function resolveFlatAsync(config, base, callback) {
        function resolveNext(i) {
            if (i >= config.length) {
                return callback(null, config);
            }

            var plugin = config[i];

            // Shortcut where string is used for plugin without any options.
            if (typeof plugin === "string") {
                plugin = config[i] = { packagePath: plugin };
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

    function resolveTreeAsync(nodes, base, scopePath, done) {
        var resolved = [];
        function resolveNext(i) {
            if (i >= nodes.length) return done(null, resolved);

            var plugin = nodes[i];

            if (typeof plugin === "string") plugin = { packagePath: plugin };

            if (isGroupNode(plugin)) {
                var groupNode = {
                    group: plugin.group,
                    imports: cloneMap(plugin.imports),
                    exports: cloneMap(plugin.exports),
                    plugins: null
                };
                resolved.push(groupNode);
                resolveTreeAsync(Array.isArray(plugin.plugins) ? plugin.plugins : [],
                    base, scopePath.concat(plugin.group), function (err, children) {
                        if (err) return done(err);
                        groupNode.plugins = children;
                        resolveNext(i + 1);
                    });
                return;
            }

            if (plugin.hasOwnProperty("packagePath") && !plugin.hasOwnProperty("setup")) {
                resolveModule(base, plugin.packagePath, function (err, defaults) {
                    if (err) return done(err);
                    var leaf = shallowCopy(plugin);
                    leaf.scopePath = scopePath.slice();
                    Object.keys(defaults).forEach(function (key) {
                        if (!leaf.hasOwnProperty(key)) leaf[key] = defaults[key];
                    });
                    leaf.packagePath = defaults.packagePath;
                    try {
                        leaf.setup = require(leaf.packagePath);
                    } catch (e) {
                        return done(e);
                    }
                    resolved.push(leaf);
                    resolveNext(i + 1);
                });
                return;
            }

            resolved.push(plugin);
            resolveNext(i + 1);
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
// Group tree compilation
//
// A compiled tree is a pure, instance-independent description of the app:
//  - leaves: real leaf plugins with scopePath and resolved provider bindings
//  - publicAliases: root-level public names pointing at a leaf service or an
//    external (already running) service
//  - rootGroupNames: group names directly below the root
//
// Compilation never writes into the user's config objects and never executes
// setup.  Every validation error names the concrete group scope path and the
// offending service name.
// ---------------------------------------------------------------------------

function addLocalName(table, name, entry, scopePath, externalNames, rootTable) {
    if (Object.prototype.hasOwnProperty.call(table, name) ||
        (table === rootTable && Object.prototype.hasOwnProperty.call(externalNames, name))) {
        throw groupConfigError("Duplicate service name '" + name + "' in group '" +
            scopeLabel(scopePath) + "': providers, export ports and explicit imports must be unique");
    }
    table[name] = entry;
}

function lookupName(table, name, scopePath, kind, port, externalNames, rootTable) {
    if (Object.prototype.hasOwnProperty.call(table, name)) return table[name];
    if (table === rootTable && Object.prototype.hasOwnProperty.call(externalNames, name)) {
        return { kind: "external", name: name };
    }
    var where = kind === "import"
        ? "group '" + scopeLabel(scopePath) + "' import '" + port + "' references unknown parent service '" + name + "'"
        : kind === "export"
            ? "group '" + scopeLabel(scopePath) + "' export '" + port + "' references unknown local service '" + name + "'"
            : "plugin in group '" + scopeLabel(scopePath) + "' consumes unknown service '" + name + "'";
    throw groupConfigError(where);
}

// Follow import/export ports until a real provider (or external service) is
// reached.  A chain that never reaches a provider is an alias-only cycle and
// is reported with every hop instead of being chased forever.
function resolveTerminal(entry, hops) {
    while (entry.kind === "import" || entry.kind === "export") {
        if (hops.indexOf(entry) !== -1) {
            var chain = hops.concat(entry).map(function (hop) {
                return scopeLabel(hop.path) + ":" + hop.port;
            }).join(" -> ");
            throw groupConfigError("Service forwarding cycle without a provider: " + chain);
        }
        hops.push(entry);
        entry = entry.target;
    }
    return entry;
}

function compileTree(tree, options) {
    options = options || {};
    var externalNames = options.externalNames || {};
    var existingRootGroupNames = options.existingRootGroupNames || {};

    // Work on a private copy so repeated instantiation of the same resolved
    // config cannot leak runtime state into the config objects.
    var working = treeHasGroups(tree) ? cloneTreeWithScopes(tree, []) : tree.map(function (node) {
        if (typeof node === "string") return node;
        var leaf = shallowCopy(node);
        if (!Array.isArray(leaf.scopePath)) leaf.scopePath = [];
        return leaf;
    });

    var leaves = [];
    var rootGroupNames = {};
    var groupInfos = [];

    // External services stay outside every group table: they are visible only
    // via root-level lookups, are never re-published, and a new root name that
    // collides with one is rejected below.
    var rootTable = {};

    function buildLevel(nodes, scopePath, table, parentTable, rootLevel) {
        var siblingGroupNames = {};

        nodes.forEach(function (node) {
            if (typeof node === "string") {
                throw groupConfigError("Unresolved plugin string in group '" + scopeLabel(scopePath) +
                    "': run resolveConfig before createApp");
            }
            if (isGroupNode(node)) {
                if (!GROUP_NAME_RE.test(node.group)) {
                    throw groupConfigError("Invalid group name '" + node.group + "' at '" +
                        scopeLabel(scopePath) + "': must start with a letter and contain only letters, digits, '_' or '-'");
                }
                if (rootLevel) {
                    if (Object.prototype.hasOwnProperty.call(rootGroupNames, node.group) ||
                        Object.prototype.hasOwnProperty.call(existingRootGroupNames, node.group)) {
                        throw groupConfigError("Duplicate root group name '" + node.group + "'");
                    }
                    rootGroupNames[node.group] = true;
                } else if (Object.prototype.hasOwnProperty.call(siblingGroupNames, node.group)) {
                    throw groupConfigError("Duplicate group name '" + node.group + "' in group '" +
                        scopeLabel(scopePath) + "'");
                }
                siblingGroupNames[node.group] = true;

                var childPath = scopePath.concat(node.group);
                var childTable = {};
                var info = {
                    node: node,
                    path: childPath,
                    table: childTable,
                    parentTable: table,
                    importEntries: [],
                    exportEntries: []
                };
                groupInfos.push(info);

                var imports = node.imports || {};
                Object.keys(imports).forEach(function (localName) {
                    var entry = {
                        kind: "import",
                        port: localName,
                        fromName: imports[localName],
                        path: childPath,
                        target: null
                    };
                    addLocalName(childTable, localName, entry, childPath, externalNames, rootTable);
                    info.importEntries.push(entry);
                });

                buildLevel(Array.isArray(node.plugins) ? node.plugins : [], childPath, childTable, table, false);

                var exportsMap = node.exports || {};
                Object.keys(exportsMap).forEach(function (parentName) {
                    var entry = {
                        kind: "export",
                        port: parentName,
                        fromName: exportsMap[parentName],
                        path: childPath,
                        target: null
                    };
                    info.exportEntries.push(entry);
                    // The parent only sees the exported port name.
                    addLocalName(table, parentName, entry, scopePath, externalNames, rootTable);
                });
                return;
            }

            // Leaf plugin.  Keep the legacy required-field validation and its
            // exact messages before any setup can run.
            if (!node.hasOwnProperty("setup")) {
                throw new Error("Plugin is missing the setup function " + JSON.stringify(node));
            }
            if (!node.hasOwnProperty("provides")) {
                throw new Error("Plugin is missing the provides array " + JSON.stringify(node));
            }
            if (!node.hasOwnProperty("consumes")) {
                throw new Error("Plugin is missing the consumes array " + JSON.stringify(node));
            }

            var leaf = {
                config: node,
                scopePath: Array.isArray(node.scopePath) ? node.scopePath.slice() : scopePath.slice(),
                table: table,
                importTerminals: {},
                depLeaves: [],
                index: leaves.length,
                output: null
            };
            leaves.push(leaf);

            node.provides.forEach(function (name) {
                addLocalName(table, name, { kind: "provide", leaf: leaf, service: name },
                    scopePath, externalNames, rootTable);
            });
        });
    }

    buildLevel(working, [], rootTable, null, true);

    // Phase 2: wire imports (parent-level lookups) and exports (local lookups).
    groupInfos.forEach(function (info) {
        info.importEntries.forEach(function (entry) {
            entry.target = lookupName(info.parentTable, entry.fromName, info.path, "import",
                entry.port, externalNames, rootTable);
        });
        info.exportEntries.forEach(function (entry) {
            entry.target = lookupName(info.table, entry.fromName, info.path, "export",
                entry.port, externalNames, rootTable);
        });
    });

    // Resolve every leaf consume to its terminal provider and collect real
    // leaf-to-leaf dependency edges (groups themselves are never nodes).
    leaves.forEach(function (leaf) {
        leaf.config.consumes.forEach(function (name) {
            var entry = lookupName(leaf.table, name, leaf.scopePath, "consume", null,
                externalNames, rootTable);
            var terminal = resolveTerminal(entry, []);
            leaf.importTerminals[name] = terminal;
            if (terminal.kind === "provide" && leaf.depLeaves.indexOf(terminal.leaf) === -1) {
                leaf.depLeaves.push(terminal.leaf);
            }
        });
    });

    // Kahn topological sort over real leaf plugins.
    var indegree = leaves.map(function () { return 0; });
    var dependents = leaves.map(function () { return []; });
    leaves.forEach(function (leaf) {
        leaf.depLeaves.forEach(function (dep) {
            if (dep === leaf) {
                throw groupConfigError("Cyclic service dependency at group '" + scopeLabel(leaf.scopePath) +
                    "': plugin provides and consumes the same service");
            }
            indegree[leaf.index]++;
            dependents[dep.index].push(leaf);
        });
    });

    var ready = [];
    leaves.forEach(function (leaf) {
        if (indegree[leaf.index] === 0) ready.push(leaf);
    });
    var sorted = [];
    while (ready.length) {
        var next = ready.shift();
        sorted.push(next);
        dependents[next.index].forEach(function (dependent) {
            indegree[dependent.index]--;
            if (indegree[dependent.index] === 0) ready.push(dependent);
        });
    }

    if (sorted.length !== leaves.length) {
        var stuck = leaves.filter(function (leaf) { return indegree[leaf.index] > 0; });
        var detail = stuck.map(function (leaf) {
            var waiting = leaf.config.consumes.filter(function (name) {
                var terminal = leaf.importTerminals[name];
                return terminal && terminal.kind === "provide" &&
                    indegree[terminal.leaf.index] > 0;
            }).map(function (name) {
                var terminal = leaf.importTerminals[name];
                return "'" + name + "' (provided in group '" +
                    scopeLabel(terminal.leaf.scopePath) + "')";
            });
            var loc = leaf.config.packagePath ? " plugin '" + leaf.config.packagePath + "'" : " inline plugin";
            return "group '" + scopeLabel(leaf.scopePath) + "'" + loc + " waits on " + waiting.join(", ");
        }).join("; ");
        throw groupConfigError("Cyclic service dependency between leaf plugins: " + detail);
    }

    // Root-level public surface.  Private group names never appear here.
    var publicAliases = [];
    Object.keys(rootTable).forEach(function (name) {
        var terminal = resolveTerminal(rootTable[name], []);
        publicAliases.push({ name: name, terminal: terminal });
    });

    return {
        leaves: leaves,
        sortedLeaves: sorted,
        publicAliases: publicAliases,
        rootGroupNames: rootGroupNames
    };
}

function packageNameFromPath(packagePath) {
    if (!packagePath) return null;
    var m = /^plugins\/([^\/]+)|\/plugins\/[^\/]+\/([^\/]+)/.exec(packagePath);
    return m && (m[1] || m[2]);
}

function Architect(config) {
    var app = this;
    app.config = config;
    app.packages = {};
    app.pluginToPackage = {};

    var isAdditionalMode;
    var services = app.services = {
        hub: {
            on: function (name, callback) {
                app.on(name, callback);
            }
        }
    };

    // Compile (and therefore fully validate) before any setup can execute.
    var compiled = compileTree(config, {
        externalNames: { hub: true },
        additionalMode: false
    });

    var rootGroupNames = compiled.rootGroupNames;
    // Every public name the app is committed to, including ones whose leaf is
    // still starting, so an additional load cannot collide before ready either.
    var reservedPublicNames = { hub: true };
    compiled.publicAliases.forEach(function (alias) { reservedPublicNames[alias.name] = true; });
    // One entry per public root name; aliases added by loadAdditionalPlugins
    // are appended here so every registration consults the same list.
    var publicAliases = compiled.publicAliases.slice();
    var queue = compiled.sortedLeaves.slice();
    // Public names that only forward an already-running external service have
    // no registering leaf and are published once their provider is available.
    // No alias can literally be named "hub": external names never enter a
    // group table, so hub is never re-published under its own name.
    var pendingExternalAliases = publicAliases.filter(function (alias) {
        return alias.terminal.kind === "external";
    });

    var destructors = [];
    var recur = 0, callnext, ready;

    function publishPublicName(publicName, serviceObject, providerLeaf, extraInfo) {
        services[publicName] = serviceObject;
        var info = extraInfo || {
            path: providerLeaf.config.packagePath,
            package: packageNameFromPath(providerLeaf.config.packagePath),
            version: providerLeaf.config.version,
            isAdditionalMode: isAdditionalMode,
            scopePath: providerLeaf.scopePath.slice()
        };
        app.pluginToPackage[publicName] = info;
        if (info.package) {
            if (!app.packages[info.package]) app.packages[info.package] = [];
            app.packages[info.package].push(publicName);
        }
        app.emit("service", publicName, serviceObject, providerLeaf ? providerLeaf.config : null);
    }

    function publishExternalAliases() {
        var remaining = [];
        pendingExternalAliases.forEach(function (alias) {
            if (!Object.prototype.hasOwnProperty.call(services, alias.terminal.name)) {
                remaining.push(alias);
                return;
            }
            var serviceObject = services[alias.terminal.name];
            var source = app.pluginToPackage[alias.terminal.name];
            var info = source
                ? shallowCopy(source)
                : { external: alias.terminal.name, scopePath: [] };
            info.scopePath = (source && source.scopePath ? source.scopePath : []).slice();
            publishPublicName(alias.name, serviceObject, null, info);
        });
        pendingExternalAliases = remaining;
    }

    function startPlugins(additional) {
        if (!queue.length) {
            publishExternalAliases();
            ready = true;
            return app.emit(additional ? "ready-additional" : "ready", app);
        }

        var leaf = queue.shift();
        var plugin = leaf.config;

        var imports = {};
        plugin.consumes.forEach(function (name) {
            var terminal = leaf.importTerminals[name];
            if (terminal.kind === "external") {
                imports[name] = services[terminal.name];
            } else {
                imports[name] = terminal.leaf.output[terminal.service];
            }
        });

        if (DEBUG) {
            recur++;
            plugin.setup(plugin, imports, register);

            while (callnext && recur <= 1) {
                callnext = false;
                startPlugins(additional);
            }
            recur--;
        }
        else {
            try {
                recur++;
                plugin.setup(plugin, imports, register);
            } catch (e) {
                e.plugin = plugin;
                app.emit("error", e);
                throw e;
            } finally {
                while (callnext && recur <= 1) {
                    callnext = false;
                    startPlugins(additional);
                }
                recur--;
            }
        }

        function register(err, provided) {
            if (err) { return app.emit("error", err); }
            var output = {};
            plugin.provides.forEach(function (name) {
                if (!provided.hasOwnProperty(name)) {
                    var err = new Error("Plugin failed to provide " + name + " service. " + JSON.stringify(plugin));
                    err.plugin = plugin;
                    return app.emit("error", err);
                }
                output[name] = provided[name];
            });
            leaf.output = output;

            // Every public alias reaching this leaf is the same object; setup
            // ran exactly once regardless of how many ports export it.
            publicAliases.forEach(function (alias) {
                if (alias.terminal.kind === "provide" && alias.terminal.leaf === leaf) {
                    publishPublicName(alias.name, output[alias.terminal.service], leaf);
                }
            });
            publishExternalAliases();

            if (provided && provided.hasOwnProperty("onDestroy"))
                destructors.push(provided.onDestroy);

            app.emit("plugin", plugin);

            if (recur) return (callnext = true);
            startPlugins(additional);
        }
    }

    // Give createApp some time to subscribe to our "ready" event
    (typeof process === "object" ? process.nextTick : setTimeout)(startPlugins);

    this.loadAdditionalPlugins = function(additionalConfig, callback){
        isAdditionalMode = true;

        exports.resolveConfig(additionalConfig, function (err, resolvedConfig) {
            if (err) return callback(err);

            var additionalCompiled;
            try {
                // Reserve both running and in-flight public names: a collision
                // must be rejected even when the first load has not finished.
                var externalNames = {};
                Object.keys(reservedPublicNames).forEach(function (name) { externalNames[name] = true; });
                additionalCompiled = compileTree(resolvedConfig, {
                    externalNames: externalNames,
                    existingRootGroupNames: rootGroupNames,
                    additionalMode: true
                });
            } catch (compileErr) {
                // Validation happens before any setup and without touching app
                // state, so the running application stays usable.
                return callback(compileErr);
            }

            app.once(ready ? "ready-additional" : "ready", function(app){
                callback(null, app);
            }); // What about error state?

            Object.keys(additionalCompiled.rootGroupNames).forEach(function (name) {
                rootGroupNames[name] = true;
            });
            additionalCompiled.publicAliases.forEach(function (alias) {
                publicAliases.push(alias);
                reservedPublicNames[alias.name] = true;
                if (alias.terminal.kind === "external") {
                    pendingExternalAliases.push(alias);
                }
            });

            if (ready) {
                queue = additionalCompiled.sortedLeaves.slice();
                // Start Loading additional plugins
                startPlugins(true);
            }
            else {
                additionalCompiled.sortedLeaves.forEach(function(item){
                    queue.push(item);
                });
            }
        });
    }

    this.destroy = function() {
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
