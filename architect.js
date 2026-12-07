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

    // Walks a config level (the root array or a group's plugins array),
    // resolving every leaf package and recursing into group nodes.  Group
    // import/export maps are only read, never rewritten.
    function resolveNodesSync(nodes, base) {
        nodes.forEach(function (plugin, index) {
            // Shortcut where string is used for plugin without any options.
            if (typeof plugin === "string") {
                plugin = nodes[index] = { packagePath: plugin };
            }
            // Group node: resolve its own plugin tree with the same base.
            if (isGroupNode(plugin)) {
                if (Array.isArray(plugin.plugins)) resolveNodesSync(plugin.plugins, base);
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
        resolveNodesAsync(config, base, callback);
    }

    // Sequential async version of resolveNodesSync: package metadata and
    // modules are loaded leaf by leaf, descending through group.plugins.
    function resolveNodesAsync(nodes, base, callback) {
        var i = 0;
        function resolveNext() {
            if (i >= nodes.length) {
                return callback(null, nodes);
            }

            var plugin = nodes[i];

            // Shortcut where string is used for plugin without any options.
            if (typeof plugin === "string") {
                plugin = nodes[i] = { packagePath: plugin };
            }

            // Group node: resolve the nested plugin tree first, then continue.
            if (isGroupNode(plugin)) {
                if (!Array.isArray(plugin.plugins)) {
                    i++;
                    return resolveNext();
                }
                return resolveNodesAsync(plugin.plugins, base, function (err) {
                    if (err) return callback(err);
                    i++;
                    resolveNext();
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

                    i++;
                    return resolveNext();
                });
                return;
            }

            i++;
            return resolveNext();
        }

        resolveNext();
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
// Grouped configuration compiler
//
// A config level is an array of leaf plugin nodes and group nodes:
//
//   { group: 'west',
//     imports: { innerName: 'parentName' },   // inner name -> parent name
//     exports: { parentName: 'innerName' },   // parent-visible name -> inner
//     plugins: [ /* leaf configs and/or nested groups */ ] }
//
// The compiler never runs a setup.  It builds per-scope name bindings, follows
// import/export ports to their terminal leaf service (or the root hub), and
// produces a flat, leaf-level startup order based on the REAL service
// dependencies.  Conflicts, missing ports and alias/leaf cycles are reported
// with the concrete group path and service name before any setup executes.
// ---------------------------------------------------------------------------

var GROUP_NAME_PATTERN = /^[A-Za-z][A-Za-z0-9_-]*$/;

function isGroupNode(node) {
    return !!node && typeof node === "object" && !Array.isArray(node) &&
        Object.prototype.hasOwnProperty.call(node, "group");
}

function groupPathLabel(path) {
    if (!path || !path.length) return "<root>";
    return "[" + path.map(function (name) { return JSON.stringify(name); }).join(", ") + "]";
}

function groupError(message, info) {
    var err = new Error(message);
    err.name = "GroupConfigError";
    if (info) {
        Object.keys(info).forEach(function (key) { err[key] = info[key]; });
    }
    return err;
}

function scopeKey(scopeId, name) {
    return scopeId + "\u0000" + name;
}

// Compiles a config tree into an execution plan.
// options.existingRootNames: names already public on a running app when an
//   additional config is loaded (their values are the live services).
// options.existingGroupNames: root group names already present on that app.
function compileGroupConfig(config, options) {
    options = options || {};
    var existingRootNames = options.existingRootNames || null;
    var existingGroupNames = options.existingGroupNames || null;
    var planId = "plan-" + (compileGroupConfig._sequence = (compileGroupConfig._sequence || 0) + 1);

    if (!Array.isArray(config)) {
        throw groupError("Architect config must be an array of plugins and groups.", { groupPath: [] });
    }

    var scopes = {};
    var leaves = [];
    var rootGroupNames = {};

    var rootScope = { id: "$root", path: [], bindings: {}, duplicates: null, isRoot: true };
    scopes[rootScope.id] = rootScope;

    // The hub stays a root-level built-in.  For incremental loads the names
    // already public on the running app are roots too (they are live objects
    // and can be imported by new groups, but nothing private is reachable).
    if (existingRootNames) {
        Object.keys(existingRootNames).forEach(function (name) {
            addBinding(rootScope, name, {
                t: "existing",
                name: name,
                source: "service already public on the running app"
            });
        });
    } else {
        rootScope.bindings.hub = { t: "hub", source: "built-in root hub" };
    }
    if (existingGroupNames) {
        Object.keys(existingGroupNames).forEach(function (name) { rootGroupNames[name] = true; });
    }

    processLevel(config, rootScope, []);

    reportConflicts();

    var terminals = {};
    Object.keys(scopes).forEach(function (scopeId) {
        Object.keys(scopes[scopeId].bindings).forEach(function (name) {
            terminals[scopeKey(scopeId, name)] = follow(scopeId, name, [], []);
        });
    });

    leaves.forEach(function (leaf) {
        leaf.consumeTerms = {};
        (leaf.config.consumes || []).forEach(function (name) {
            leaf.consumeTerms[name] = follow(leaf.scope, name, [], []);
        });
    });

    var orderLeaves = topoSortLeaves();

    // Every root-visible public name that aliases a terminal leaf service.
    // Multiple root names (multi-level ports, two export aliases) map to the
    // same terminal key and therefore to the same registered object.
    var publicAliasesByTerminal = {};
    var rootPublic = {};
    Object.keys(rootScope.bindings).forEach(function (rootName) {
        var term = terminals[scopeKey(rootScope.id, rootName)];
        rootPublic[rootName] = term;
        if (term.kind === "leaf") {
            var key = leafServiceKey(term.uid, term.name);
            if (!publicAliasesByTerminal[key]) publicAliasesByTerminal[key] = [];
            publicAliasesByTerminal[key].push(rootName);
        }
    });

    // Each leaf carries its own plan's alias map: an additional config is
    // compiled separately (its leaf uids restart) but shares the driver queue.
    leaves.forEach(function (leaf) { leaf.aliasesByTerminal = publicAliasesByTerminal; });

    return {
        planId: planId,
        leaves: leaves,
        orderLeaves: orderLeaves,
        scopes: scopes,
        terminals: terminals,
        rootPublic: rootPublic,
        publicAliasesByTerminal: publicAliasesByTerminal,
        rootGroupNames: Object.keys(rootGroupNames)
    };

    function leafServiceKey(uid, name) {
        return uid + "\u0000" + name;
    }

    function addBinding(scope, name, link) {
        if (Object.prototype.hasOwnProperty.call(scope.bindings, name)) {
            if (!scope.duplicates) scope.duplicates = {};
            if (!scope.duplicates[name]) scope.duplicates[name] = [scope.bindings[name]];
            scope.duplicates[name].push(link);
            return;
        }
        scope.bindings[name] = link;
    }

    function reportConflicts() {
        Object.keys(scopes).forEach(function (scopeId) {
            var scope = scopes[scopeId];
            if (!scope.duplicates) return;
            Object.keys(scope.duplicates).forEach(function (name) {
                var links = scope.duplicates[name];
                var details = links.map(function (link) {
                    return "  - " + (link.source || "binding");
                }).join("\n");
                throw groupError(
                    'Service name "' + name + '" conflicts inside group path ' + groupPathLabel(scope.path) +
                    ":\n" + details +
                    "\nA name may be bound by only one of: a direct plugin provides, a direct child group export port, or an explicit imports key.",
                    { groupPath: scope.path.slice(), serviceName: name, conflict: true }
                );
            });
        });
    }

    // Builds the bindings for one config level whose containing scope is
    // `scope` (root scope for the top array, a group's inner scope for its
    // plugins array).
    function processLevel(nodes, scope, path) {
        if (nodes === undefined || nodes === null) nodes = [];
        if (!Array.isArray(nodes)) {
            var owner = path.length ? 'group "' + path[path.length - 1] + '"' : "config";
            throw groupError(owner + ' must contain a "plugins" array.', { groupPath: path.slice() });
        }

        var siblingGroupNames = {};

        // Pass 1: group nodes.  Create the group's inner scope, wire its
        // imports into that inner scope and its exports into THIS scope,
        // then recurse into the group's plugins.
        nodes.forEach(function (node) {
            if (typeof node === "string" || !isGroupNode(node)) return;

            var groupName = node.group;
            if (typeof groupName !== "string" || !GROUP_NAME_PATTERN.test(groupName)) {
                throw groupError(
                    'Invalid group name ' + JSON.stringify(groupName) + " at " + groupPathLabel(path) +
                    ": group names must start with a letter and contain only letters, digits, underscores or hyphens.",
                    { groupPath: path.slice(), serviceName: groupName }
                );
            }
            if (siblingGroupNames[groupName] || (scope.isRoot && rootGroupNames[groupName])) {
                throw groupError(
                    'Duplicate group name "' + groupName + '" at ' + groupPathLabel(path) +
                    ": group is the unique identifier of its layer; sibling groups must have distinct names.",
                    { groupPath: path.slice(), serviceName: groupName, duplicateGroup: true }
                );
            }
            siblingGroupNames[groupName] = true;
            if (scope.isRoot) rootGroupNames[groupName] = true;

            var innerPath = path.concat([groupName]);
            var innerId = scopeIdFor(innerPath);
            var innerScope = { id: innerId, path: innerPath, bindings: {}, duplicates: null, groupNode: node };
            scopes[innerId] = innerScope;

            var importsMap = node.imports || {};
            if (typeof importsMap !== "object" || Array.isArray(importsMap)) {
                throw groupError('Group "' + groupName + '" has an invalid imports map; expected an object.', { groupPath: innerPath.slice() });
            }
            Object.keys(importsMap).forEach(function (innerName) {
                var parentName = importsMap[innerName];
                if (typeof parentName !== "string" || !parentName) {
                    throw groupError(
                        'Group ' + groupPathLabel(innerPath) + ' imports key "' + innerName +
                        '" must map to a parent service name string, got ' + JSON.stringify(parentName) + ".",
                        { groupPath: innerPath.slice(), serviceName: innerName }
                    );
                }
                addBinding(innerScope, innerName, {
                    t: "jump",
                    scope: scope.id,
                    name: parentName,
                    hops: [{
                        path: innerPath.slice(),
                        text: "group " + groupPathLabel(innerPath) + ' import "' + innerName + '" <- parent service "' + parentName + '"'
                    }],
                    source: 'explicit imports key "' + innerName + '" (from parent "' + parentName + '") of group ' + groupPathLabel(innerPath)
                });
            });

            var exportsMap = node.exports || {};
            if (typeof exportsMap !== "object" || Array.isArray(exportsMap)) {
                throw groupError('Group "' + groupName + '" has an invalid exports map; expected an object.', { groupPath: innerPath.slice() });
            }
            Object.keys(exportsMap).forEach(function (parentName) {
                var innerName = exportsMap[parentName];
                if (typeof innerName !== "string" || !innerName) {
                    throw groupError(
                        'Group ' + groupPathLabel(innerPath) + ' exports key "' + parentName +
                        '" must map to an inner service name string, got ' + JSON.stringify(innerName) + ".",
                        { groupPath: innerPath.slice(), serviceName: parentName }
                    );
                }
                addBinding(scope, parentName, {
                    t: "jump",
                    scope: innerScope.id,
                    name: innerName,
                    hops: [{
                        path: innerPath.slice(),
                        text: "group " + groupPathLabel(innerPath) + ' export "' + parentName + '" -> inner service "' + innerName + '"'
                    }],
                    source: 'direct child group ' + groupPathLabel(innerPath) + ' export port "' + parentName + '" (inner "' + innerName + '")'
                });
            });

            processLevel(node.plugins, innerScope, innerPath);
        });

        // Pass 2: leaf plugin nodes -> provider bindings in this scope and
        // leaf execution records.  Tree order is kept as the deterministic
        // tie-break for the topological sort.
        nodes.forEach(function (node) {
            var cfg = node;
            if (typeof node === "string") cfg = { packagePath: node };
            if (!cfg || typeof cfg !== "object" || Array.isArray(cfg) || isGroupNode(cfg)) return;

            validateLeaf(cfg, path);

            var uid = "leaf-" + (leaves.length + 1);
            var leaf = {
                uid: uid,
                planId: planId,
                config: cfg,
                scope: scope.id,
                scopePath: path.slice(),
                orderIndex: leaves.length
            };
            leaves.push(leaf);

            // Expose the scope path to setup(options) and to the "plugin"
            // event.  This only enriches the real leaf config; packagePath
            // is never rewritten and group maps are never touched.
            cfg.scopePath = leaf.scopePath.slice();

            (cfg.provides || []).forEach(function (serviceName) {
                addBinding(scope, serviceName, {
                    t: "leaf",
                    uid: uid,
                    name: serviceName,
                    source: "direct plugin " + pluginLabel(cfg) + " provides \"" + serviceName + "\""
                });
            });
        });
    }

    function validateLeaf(cfg, path) {
        var where = "leaf plugin at group path " + groupPathLabel(path);
        if (!cfg.hasOwnProperty("setup") || typeof cfg.setup !== "function") {
            throw groupError("Plugin is missing the setup function " + JSON.stringify(cfg) + " (" + where + ")", { groupPath: path.slice() });
        }
        if (!Array.isArray(cfg.provides)) {
            throw groupError("Plugin is missing the provides array " + JSON.stringify(cfg) + " (" + where + ")", { groupPath: path.slice() });
        }
        if (!Array.isArray(cfg.consumes)) {
            throw groupError("Plugin is missing the consumes array " + JSON.stringify(cfg) + " (" + where + ")", { groupPath: path.slice() });
        }
    }

    // Follows a visible name through port jumps to the terminal provider.
    // `trail` holds scope/name keys currently on the chain so a port-only
    // alias ring is reported instead of being followed forever.
    function follow(scopeId, name, trail, hops) {
        var key = scopeKey(scopeId, name);
        for (var i = 0; i < trail.length; i++) {
            if (trail[i] === key) {
                throw groupError(buildAliasCycleMessage(hops, key), { groupPath: scopes[scopeId].path.slice(), serviceName: name, aliasCycle: true });
            }
        }
        var scope = scopes[scopeId];
        var link = scope.bindings[name];
        if (!link) {
            var missingMessage =
                'Service "' + name + '" cannot be resolved at group path ' + groupPathLabel(scope.path) +
                ": no direct plugin provides it, no direct child group exports it, and it is not declared in imports.";
            if (hops.length) {
                missingMessage += "\nPort chain followed:\n" + hops.map(function (hop) { return "  " + hop.text; }).join("\n");
            }
            throw groupError(missingMessage, { groupPath: scope.path.slice(), serviceName: name, missingPort: true });
        }
        trail.push(key);
        if (link.hops) link.hops.forEach(function (hop) { hops.push(hop); });
        if (link.t === "leaf") return { kind: "leaf", uid: link.uid, name: link.name };
        if (link.t === "hub") return { kind: "hub" };
        if (link.t === "existing") return { kind: "existing", name: link.name };
        if (link.t === "jump") return follow(link.scope, link.name, trail, hops);
        throw groupError('Internal error: unresolved binding for "' + name + '" at ' + groupPathLabel(scope.path) + ".", { groupPath: scope.path.slice(), serviceName: name });
    }

    function buildAliasCycleMessage(hops, repeatKey) {
        var lines = [
            "Port alias cycle detected before any plugin setup (imports/exports forward in a ring with no real provider):"
        ];
        hops.forEach(function (hop) { lines.push("  " + hop.text); });
        var parts = repeatKey.split("\u0000");
        var repeatScope = scopes[parts[0]];
        lines.push("  -> the chain returns to service \"" + parts[1] + "\" at group path " + groupPathLabel(repeatScope && repeatScope.path));
        return lines.join("\n");
    }

    // Leaf-level topological sort over REAL service edges.  A leaf that
    // consumes a name resolved to another leaf's provided service depends on
    // that leaf; group boundaries are irrelevant to this graph.
    function topoSortLeaves() {
        var byUid = {};
        leaves.forEach(function (leaf) { byUid[leaf.uid] = leaf; });

        var edgeDetails = {};
        var providerSet = {};
        leaves.forEach(function (leaf) {
            edgeDetails[leaf.uid] = [];
            providerSet[leaf.uid] = {};
            Object.keys(leaf.consumeTerms || {}).forEach(function (consumeName) {
                var term = leaf.consumeTerms[consumeName];
                if (term.kind !== "leaf") return;
                providerSet[leaf.uid][term.uid] = true;
                edgeDetails[leaf.uid].push({ providerUid: term.uid, consumeName: consumeName, provideName: term.name });
            });
        });

        var waiting = {};
        var pending = {};
        leaves.forEach(function (leaf) {
            var providers = Object.keys(providerSet[leaf.uid]);
            pending[leaf.uid] = providers.length;
            providers.forEach(function (providerUid) {
                if (!waiting[providerUid]) waiting[providerUid] = [];
                waiting[providerUid].push(leaf.uid);
            });
        });

        var remaining = {};
        leaves.forEach(function (leaf) { remaining[leaf.uid] = true; });

        var ready = leaves.filter(function (leaf) { return pending[leaf.uid] === 0; })
            .sort(byOrderIndex).map(function (leaf) { return leaf.uid; });
        var ordered = [];

        while (ready.length) {
            // Deterministic tie-break: earliest leaf in tree walk order.
            var best = 0;
            for (var r = 1; r < ready.length; r++) {
                if (byUid[ready[r]].orderIndex < byUid[ready[best]].orderIndex) best = r;
            }
            var uid = ready.splice(best, 1)[0];
            ordered.push(uid);
            delete remaining[uid];

            (waiting[uid] || []).forEach(function (consumerUid) {
                if (!remaining[consumerUid]) return;
                pending[consumerUid] -= 1;
                if (pending[consumerUid] === 0) ready.push(consumerUid);
            });
        }

        if (ordered.length < leaves.length) {
            throw buildLeafCycleError(remaining, edgeDetails, byUid);
        }
        return ordered.map(function (uid) { return byUid[uid]; });
    }

    function byOrderIndex(a, b) { return a.orderIndex - b.orderIndex; }

    function buildLeafCycleError(remaining, edgeDetails, byUid) {
        // DFS over consumer -> provider edges restricted to unscheduled leaves
        // to extract one concrete cycle with its group paths and service names.
        var color = {};
        var stack = [];
        var cycleUids = null;

        function dfs(uid) {
            color[uid] = 1;
            stack.push(uid);
            var edges = edgeDetails[uid] || [];
            for (var i = 0; i < edges.length; i++) {
                var providerUid = edges[i].providerUid;
                if (!remaining[providerUid]) continue;
                if (color[providerUid] === 1) {
                    cycleUids = stack.slice(stack.indexOf(providerUid)).concat([providerUid]);
                    return true;
                }
                if (!color[providerUid] && dfs(providerUid)) return true;
            }
            stack.pop();
            color[uid] = 2;
            return false;
        }

        leaves.forEach(function (leaf) {
            if (!cycleUids && remaining[leaf.uid] && !color[leaf.uid]) dfs(leaf.uid);
        });

        var lines = ["Cyclic dependency between real leaf plugins detected before any plugin setup:"];
        if (cycleUids) {
            for (var i = 0; i < cycleUids.length - 1; i++) {
                var consumer = byUid[cycleUids[i]];
                var providerUid = cycleUids[i + 1];
                var edge = (edgeDetails[cycleUids[i]] || []).filter(function (e) { return e.providerUid === providerUid; })[0];
                lines.push(
                    "  leaf " + pluginLabel(consumer.config) + " at group path " + groupPathLabel(consumer.scopePath) +
                    ' consumes "' + (edge ? edge.consumeName : "?") + '" which is provided by leaf ' +
                    pluginLabel(byUid[providerUid].config) + " at group path " +
                    groupPathLabel(byUid[providerUid].scopePath) +
                    ' as "' + (edge ? edge.provideName : "?") + '"'
                );
            }
        } else {
            Object.keys(remaining).forEach(function (uid) {
                var leaf = byUid[uid];
                (edgeDetails[uid] || []).forEach(function (edge) {
                    lines.push(
                        "  leaf " + pluginLabel(leaf.config) + " at group path " + groupPathLabel(leaf.scopePath) +
                        ' consumes "' + edge.consumeName + '" -> provider "' + edge.provideName +
                        '" at group path ' + groupPathLabel(byUid[edge.providerUid] && byUid[edge.providerUid].scopePath)
                    );
                });
            });
        }
        lines.push("Group boundaries are not treated as startup nodes; the cycle is between the leaf services above.");
        return groupError(lines.join("\n"), { leafCycle: true });
    }
}

function scopeIdFor(path) {
    return "$scope$" + path.join("\u0001");
}

function pluginLabel(cfg) {
    if (!cfg) return "<unknown plugin>";
    if (cfg.packagePath) return JSON.stringify(cfg.packagePath);
    if (cfg.name) return JSON.stringify(cfg.name);
    if (cfg.setup && cfg.setup.name) return 'setup "' + cfg.setup.name + '"';
    return "<inline plugin>";
}

// Best-effort package name for pluginToPackage / packages bookkeeping.  Keeps
// the historical plugins/<name> extraction and falls back to the path's
// final segment so grouped fixtures are recorded sensibly.
function packageNameFor(plugin) {
    var p = plugin && plugin.packagePath;
    if (typeof p !== "string" || !p) return undefined;
    var m = /^plugins\/([^\/]+)|\/plugins\/[^\/]+\/([^\/]+)/.exec(p);
    if (m && (m[1] || m[2])) {
        var name = m[1] || m[2];
        return name.replace(/\.js$/, "");
    }
    var segments = p.replace(/[\\/]+$/, "").split(/[\\/]/);
    var last = segments[segments.length - 1];
    if (!last) return undefined;
    return last.replace(/\.js$/, "");
}

function Architect(config) {
    var app = this;
    app.config = config;
    app.packages = {};
    app.pluginToPackage = {};

    // Compile/validate the whole grouped tree before anything is started.
    // Throws synchronously so createApp's callback receives the error.
    var plan = compileGroupConfig(config);
    app.groupPlan = plan;

    var isAdditionalMode = false;
    var services = app.services = {
        hub: {
            on: function (name, callback) {
                app.on(name, callback);
            }
        }
    };

    var rootGroupNames = {};
    plan.rootGroupNames.forEach(function (name) { rootGroupNames[name] = true; });

    var destructors = [];
    // Terminal service objects keyed by leaf uid + local provided name.
    var serviceObjects = {};

    // Leaf-level startup queue in real dependency order.
    var leafQueue = plan.orderLeaves.slice();

    var recur = 0, callnext, ready;

    function resolveImportObject(leaf, consumeName) {
        var term = leaf.consumeTerms[consumeName];
        if (!term) {
            // Should have been rejected at compile time; keep a hard failure.
            throw new Error('Service "' + consumeName + '" unavailable for leaf at group path ' + groupPathLabel(leaf.scopePath));
        }
        if (term.kind === "hub") return services.hub;
        if (term.kind === "existing") return services[term.name];
        return serviceObjects[leafObjectKey(leaf.planId, term.uid, term.name)];
    }

    function leafObjectKey(planId, uid, name) {
        return planId + "\u0000" + uid + "\u0000" + name;
    }

    function startPlugins(additional) {
        var leaf = leafQueue.shift();
        if (!leaf) {
            ready = true;
            return app.emit(additional ? "ready-additional" : "ready", app);
        }

        var plugin = leaf.config;

        var imports = {};
        if (plugin.consumes) {
            plugin.consumes.forEach(function (name) {
                imports[name] = resolveImportObject(leaf, name);
            });
        }

        var packageName = packageNameFor(plugin);
        if (packageName) {
            if (!app.packages[packageName]) app.packages[packageName] = [];
        }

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
            plugin.provides.forEach(function (name) {
                if (!provided || !provided.hasOwnProperty(name)) {
                    var err = new Error("Plugin failed to provide " + name + " service. " + JSON.stringify(plugin));
                    err.plugin = plugin;
                    return app.emit("error", err);
                }

                // The leaf's own local service object, regardless of how many
                // ports alias it at the root.  Keys are plan-namespaced because
                // loadAdditionalPlugins compiles a separate plan whose leaf
                // uids restart at leaf-1 while sharing this driver queue.
                var service = provided[name];
                serviceObjects[leafObjectKey(leaf.planId, leaf.uid, name)] = service;

                // Publish every root-visible public name that forwards here
                // (root plugin name, one-level export, multi-level port or
                // multiple aliases).  All aliases reference the same object.
                var aliasMap = leaf.aliasesByTerminal || plan.publicAliasesByTerminal;
                var publicNames = aliasMap[leaf.uid + "\u0000" + name] || [name];
                publicNames.forEach(function (publicName) {
                    services[publicName] = service;
                    app.pluginToPackage[publicName] = {
                        path: plugin.packagePath,
                        package: packageName,
                        version: plugin.version,
                        isAdditionalMode: isAdditionalMode,
                        scopePath: leaf.scopePath.slice()
                    };
                    if (packageName) app.packages[packageName].push(publicName);

                    app.emit("service", publicName, service, plugin);
                });
            });
            if (provided && provided.hasOwnProperty("onDestroy"))
                destructors.push(provided.onDestroy);

            app.emit("plugin", plugin);

            if (recur) return (callnext = true);
            startPlugins(additional);
        }
    }

    // Give createApp some time to subscribe to our "ready" event
    (typeof process === "object" ? process.nextTick : setTimeout)(startPlugins);

    this.loadAdditionalPlugins = function (additionalConfig, callback) {
        isAdditionalMode = true;

        exports.resolveConfig(additionalConfig, function (err, resolvedConfig) {
            if (err) return callback(err);

            // Compile the new tree against the app's CURRENT public surface:
            // new groups may import only root-public services; private names
            // of existing groups are not present here and stay unreachable.
            var additionalPlan;
            try {
                additionalPlan = compileGroupConfig(resolvedConfig, {
                    existingRootNames: services,
                    existingGroupNames: rootGroupNames
                });
            } catch (compileErr) {
                return callback(compileErr);
            }

            app.once(ready ? "ready-additional" : "ready", function (readyApp) {
                callback(null, readyApp);
            }); // What about error state?

            additionalPlan.rootGroupNames.forEach(function (name) { rootGroupNames[name] = true; });
            leafQueue = leafQueue.concat(additionalPlan.orderLeaves);

            if (ready) {
                // Start Loading additional plugins
                startPlugins(true);
            }
        });
    };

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
