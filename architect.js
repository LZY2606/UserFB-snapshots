( // Module boilerplate to support node.js and AMD.
  (typeof module !== "undefined" && function (m) { module.exports = m(require('events')); }) ||
  (typeof define === "function" && function (m) { define(["events"], m); })
)(function (events) {
"use strict";
var EventEmitter = events.EventEmitter;

var exports = {};

// Filled in by the node/AMD sections below.  Used by createApp so that a
// raw config can be normalized without mutating the caller's objects.
var normalizeConfigSync = null;
var nextScopeUid = 0;
var GROUP_NAME_PATTERN = /^[A-Za-z][A-Za-z0-9_-]*$/;

function formatPath(scopePath) {
    return scopePath.length ? scopePath.join("/") : "<root>";
}

function isGroupNode(node) {
    return node && typeof node === "object" && !Array.isArray(node) &&
        node.hasOwnProperty("group");
}

function validateGroupName(name, parentPath) {
    if (typeof name !== "string" || !GROUP_NAME_PATTERN.test(name)) {
        throw new Error("Invalid group name " + JSON.stringify(name) +
            " at group path " + formatPath(parentPath) +
            "; group names must start with a letter and contain only letters, digits, '_' or '-'");
    }
}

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

    normalizeConfigSync = resolveConfigSync;
    exports.getBasePath = function () { return basePath; };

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

    function copyOwnProperties(source) {
        var copy = {};
        Object.keys(source).forEach(function (key) { copy[key] = source[key]; });
        return copy;
    }

    function copyServiceMap(value, kind, groupName, parentPath) {
        if (value === undefined || value === null) return {};
        if (typeof value !== "object" || Array.isArray(value)) {
            throw new Error("Group '" + groupName + "' has an invalid " + kind +
                " map at group path " + formatPath(parentPath));
        }
        var copy = {};
        Object.keys(value).forEach(function (key) {
            if (typeof value[key] !== "string" || !value[key]) {
                throw new Error("Group '" + groupName + "' " + kind + " entry '" + key +
                    "' must be a service name (group path " + formatPath(parentPath) + ")");
            }
            copy[key] = value[key];
        });
        return copy;
    }

    // Normalization uses the shared isGroupNode/validateGroupName definitions
    // from the module scope.
    function normalizePluginSync(plugin, scopePath, base) {
        if (typeof plugin === "string") plugin = { packagePath: plugin };
        var copy = copyOwnProperties(plugin);
        if (copy.hasOwnProperty("packagePath") && !copy.hasOwnProperty("setup")) {
            var defaults = resolveModuleSync(base, copy.packagePath);
            Object.keys(defaults).forEach(function (key) {
                if (!copy.hasOwnProperty(key)) copy[key] = defaults[key];
            });
            copy.packagePath = defaults.packagePath;
            copy.setup = require(copy.packagePath);
        }
        if (Array.isArray(copy.provides)) copy.provides = copy.provides.slice();
        if (Array.isArray(copy.consumes)) copy.consumes = copy.consumes.slice();
        copy.scopePath = scopePath.slice();
        return copy;
    }

    function normalizeGroupSync(group, scopePath, base) {
        validateGroupName(group.group, scopePath);
        if (!Array.isArray(group.plugins)) {
            throw new Error("Group '" + group.group + "' at group path " +
                formatPath(scopePath.concat(group.group)) + " must have a plugins array");
        }
        var copy = copyOwnProperties(group);
        copy.imports = copyServiceMap(group.imports, "imports", group.group, scopePath);
        copy.exports = copyServiceMap(group.exports, "exports", group.group, scopePath);
        var childPath = scopePath.concat(group.group);
        copy.plugins = group.plugins.map(function (plugin) {
            return normalizeNodeSync(plugin, childPath, base);
        });
        copy.scopePath = scopePath.slice();
        return copy;
    }

    function normalizeNodeSync(node, scopePath, base) {
        if (typeof node === "string") return normalizePluginSync(node, scopePath, base);
        if (!node || typeof node !== "object" || Array.isArray(node)) {
            throw new Error("Invalid plugin or group config at group path " +
                formatPath(scopePath));
        }
        if (isGroupNode(node)) return normalizeGroupSync(node, scopePath, base);
        return normalizePluginSync(node, scopePath, base);
    }

    function resolveConfigSync(config, base) {
        if (!Array.isArray(config)) {
            throw new Error("Architect config must be an array");
        }
        base = base || process.cwd();
        return config.map(function (node) {
            return normalizeNodeSync(node, [], base);
        });
    }

    function normalizePluginAsync(plugin, scopePath, base, callback) {
        if (typeof plugin === "string") plugin = { packagePath: plugin };
        var copy = copyOwnProperties(plugin);
        if (!copy.hasOwnProperty("packagePath") || copy.hasOwnProperty("setup")) {
            return finish();
        }
        resolveModule(base, copy.packagePath, function (err, defaults) {
            if (err) return callback(err);
            Object.keys(defaults).forEach(function (key) {
                if (!copy.hasOwnProperty(key)) copy[key] = defaults[key];
            });
            copy.packagePath = defaults.packagePath;
            try {
                copy.setup = require(copy.packagePath);
            } catch (e) {
                return callback(e);
            }
            finish();
        });
        function finish() {
            if (Array.isArray(copy.provides)) copy.provides = copy.provides.slice();
            if (Array.isArray(copy.consumes)) copy.consumes = copy.consumes.slice();
            copy.scopePath = scopePath.slice();
            callback(null, copy);
        }
    }

    function normalizeGroupAsync(group, scopePath, base, callback) {
        var copy;
        try {
            validateGroupName(group.group, scopePath);
            if (!Array.isArray(group.plugins)) {
                throw new Error("Group '" + group.group + "' at group path " +
                    formatPath(scopePath.concat(group.group)) + " must have a plugins array");
            }
            copy = copyOwnProperties(group);
            copy.imports = copyServiceMap(group.imports, "imports", group.group, scopePath);
            copy.exports = copyServiceMap(group.exports, "exports", group.group, scopePath);
            copy.scopePath = scopePath.slice();
        } catch (e) {
            return callback(e);
        }
        var childPath = scopePath.concat(group.group);
        copy.plugins = [];
        var index = 0;
        function next(err, normalized) {
            if (err) return callback(err);
            if (normalized) copy.plugins.push(normalized);
            if (index >= group.plugins.length) return callback(null, copy);
            normalizeNodeAsync(group.plugins[index++], childPath, base, next);
        }
        next();
    }

    function normalizeNodeAsync(node, scopePath, base, callback) {
        if (typeof node === "string") node = { packagePath: node };
        if (!node || typeof node !== "object" || Array.isArray(node)) {
            return callback(new Error("Invalid plugin or group config at group path " +
                formatPath(scopePath)));
        }
        if (isGroupNode(node)) return normalizeGroupAsync(node, scopePath, base, callback);
        return normalizePluginAsync(node, scopePath, base, callback);
    }

    function resolveConfigAsync(config, base, callback) {
        if (!Array.isArray(config)) {
            return callback(new Error("Architect config must be an array"));
        }
        base = base || process.cwd();
        var normalized = [];
        var index = 0;
        function next(err, node) {
            if (err) return callback(err);
            if (node) normalized.push(node);
            if (index >= config.length) return callback(null, normalized);
            normalizeNodeAsync(config[index++], [], base, next);
        }
        next();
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
                var parent = resolve(base, '..');
                if (parent === base) break;
                base = parent;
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
// Scope tree
//
// A group is an isolation boundary, not a start node.  Its local namespace is
// made of the services its direct leaf plugins provide, the export keys of its
// direct child groups, and its explicit imports.  Only its explicit export
// ports are visible to the parent.  The root config array is a scope whose
// namespace is public: root leaf provides and top-level group export keys are
// the app services.
// -------------------------------------------------------------------------

function makeScope(node, parent, scopePath, isGroup) {
    return {
        node: node,
        parent: parent,
        scopePath: isGroup ? scopePath.concat(node.group) : scopePath,
        isGroup: isGroup,
        groupName: isGroup ? node.group : null,
        children: [],
        localProviders: {},   // local name -> leaf plugin that provides it
        imports: {},          // local name -> parent-visible name
        exports: {},          // parent-visible name -> local name
        localCache: {},
        exportCache: {},
        plugins: [],
        uid: "scope" + (++nextScopeUid)
    };
}

function rootScope(config) {
    var node = {group: "@root", imports: {}, exports: {}, plugins: config};
    var scope = makeScope(node, null, [], true);
    scope.scopePath = [];
    scope.top = true;
    return scope;
}

function validatePluginConfig(plugin, scopePath) {
    if (!plugin.hasOwnProperty("setup") || typeof plugin.setup !== "function") {
        throw new Error("Plugin is missing the setup function at group path " +
            formatPath(scopePath));
    }
    if (!plugin.hasOwnProperty("provides")) {
        throw new Error("Plugin is missing the provides array at group path " +
            formatPath(scopePath));
    }
    if (!plugin.hasOwnProperty("consumes")) {
        throw new Error("Plugin is missing the consumes array at group path " +
            formatPath(scopePath));
    }
    if (!Array.isArray(plugin.provides) || !Array.isArray(plugin.consumes)) {
        throw new Error("Plugin has non-array provides/consumes at group path " +
            formatPath(scopePath));
    }
}

function conflictError(scope, name, detail) {
    var err = new Error("Conflicting service '" + name + "' at group path " +
        formatPath(scope.scopePath) + (detail ? ": " + detail : ""));
    err.groupPath = formatPath(scope.scopePath);
    err.service = name;
    return err;
}

function buildScopeTree(config, lookup) {
    var root = rootScope(config);
    root.node.plugins = config;

    // Constructs scope skeleton, validates names, and fills local tables of
    // all groups.  Providers and child export keys share a local namespace.
    function build(scope) {
        var node = scope.node;
        if (!scope.isGroup) {
            validatePluginConfig(node, scope.scopePath);
            return;
        }
        if (!node.imports || typeof node.imports !== "object" || Array.isArray(node.imports)) {
            throw new Error("Group '" + scope.groupName + "' at group path " +
                formatPath(scope.scopePath) + " has an invalid imports map");
        }
        if (!node.exports || typeof node.exports !== "object" || Array.isArray(node.exports)) {
            throw new Error("Group '" + scope.groupName + "' at group path " +
                formatPath(scope.scopePath) + " has an invalid exports map");
        }
        if (scope.scopePath.length) {
            for (var i = 0; i < scope.scopePath.length; i++) {
                if (typeof scope.scopePath[i] !== "string" ||
                    !GROUP_NAME_PATTERN.test(scope.scopePath[i])) {
                    throw new Error("Invalid group name " + JSON.stringify(scope.scopePath[i]) +
                        " at group path " + formatPath(scope.scopePath));
                }
            }
        }

        var seenGroups = {};
        node.plugins.forEach(function (pluginNode) {
            if (isGroupNode(pluginNode)) {
                validateGroupName(pluginNode.group, scope.scopePath);
                if (seenGroups.hasOwnProperty(pluginNode.group)) {
                    throw conflictError(scope, pluginNode.group,
                        "duplicate child group name in group path " +
                        formatPath(scope.scopePath));
                }
                seenGroups[pluginNode.group] = true;
                var groupChild = makeScope(pluginNode, scope, scope.scopePath, true);
                scope.children.push(groupChild);
                build(groupChild);
            } else {
                var pluginChild = makeScope(pluginNode, scope, scope.scopePath, false);
                validatePluginConfig(pluginNode, scope.scopePath);
                scope.children.push(pluginChild);
                scope.plugins.push(pluginChild);
                pluginNode.provides.forEach(function (name) {
                    if (scope.localProviders.hasOwnProperty(name)) {
                        throw conflictError(scope, name,
                            "two plugins in this group provide the same service");
                    }
                    scope.localProviders[name] = pluginChild;
                });
            }
        });

        // Child groups' export keys are visible in this group (or at root).
        scope.children.forEach(function (child) {
            if (!child.isGroup) return;
            Object.keys(child.node.exports).forEach(function (publicName) {
                if (scope.localProviders.hasOwnProperty(publicName)) {
                    throw conflictError(scope, publicName,
                        "a direct plugin provider and a child group export port share the name");
                }
                if (scope.imports.hasOwnProperty(publicName)) {
                    throw conflictError(scope, publicName,
                        "an explicit import and a child group export port share the name");
                }
                if (scope.reservedExports && scope.reservedExports[publicName]) {
                    throw conflictError(scope, publicName,
                        "two child groups export the same port name");
                }
                scope.reservedExports = scope.reservedExports || {};
                scope.reservedExports[publicName] = child;
            });
        });

        Object.keys(node.imports).forEach(function (localName) {
            if (scope.localProviders.hasOwnProperty(localName)) {
                throw conflictError(scope, localName,
                    "a provider and an explicit import share the name");
            }
            if (scope.reservedExports && scope.reservedExports[localName]) {
                throw conflictError(scope, localName,
                    "a child group export port and an explicit import share the name");
            }
            if (node.exports && node.exports.hasOwnProperty(localName)) {
                throw conflictError(scope, localName,
                    "an explicit import and this group's own export port share the name");
            }
            scope.imports[localName] = node.imports[localName];
        });
        Object.keys(node.exports).forEach(function (publicName) {
            if (scope.localProviders.hasOwnProperty(publicName)) {
                throw conflictError(scope, publicName,
                    "a provider and this group's own export port share the name");
            }
            if (scope.reservedExports && scope.reservedExports[publicName]) {
                throw conflictError(scope, publicName,
                    "a child group export port and this group's own export port share the name");
            }
            scope.exports[publicName] = node.exports[publicName];
        });
        // Root has no explicit exports map; its public namespace is local.
        if (scope === root) scope.exports = {};
    }

    build(root);

    // Marks the resolution currently being attempted, so that a port chain
    // leading back into itself is reported as a concrete service rather than
    // chased forever.
    var inProgress = {};

    function key(scope, kind, name) {
        return scope.uid + "|" + kind + "|" + name;
    }

    function hubTarget() {
        return {provider: null, serviceName: "hub", hub: true};
    }

    // Resolves a name as seen inside a scope (local namespace).
    function resolveLocal(scope, name, trace) {
        if (scope.localCache.hasOwnProperty(name)) return scope.localCache[name];

        var k = key(scope, "local", name);
        if (inProgress[k]) {
            throw cycleError(scope.scopePath, name, trace);
        }

        if (scope.localProviders.hasOwnProperty(name)) {
            return cache(scope, name, {
                provider: scope.localProviders[name],
                serviceName: name,
                pluginScope: scope
            });
        }
        if (scope.imports.hasOwnProperty(name)) {
            inProgress[k] = true;
            try {
                var target = resolveParent(scope.parent, scope.imports[name], trace.concat(name));
                if (!target) {
                    throw missingImportError(scope, name, scope.imports[name]);
                }
                return cache(scope, name, target);
            } finally {
                delete inProgress[k];
            }
        }
        // Direct child group export ports are part of the local namespace.
        for (var i = 0; i < scope.children.length; i++) {
            var child = scope.children[i];
            if (!child.isGroup) continue;
            if (child.exports.hasOwnProperty(name)) {
                return cache(scope, name, resolveExport(child, name, trace.concat(name)));
            }
        }
        if (scope.top) {
            if (name === "hub") return cache(scope, name, hubTarget());
            if (lookup && lookup(name)) {
                return cache(scope, name, {external: true, serviceName: name});
            }
        }
        return null;
    }

    function cache(scope, name, target) {
        scope.localCache[name] = target;
        return target;
    }

    // A name as seen by the parent of a child scope.  Imports name a service
    // visible in the parent's own namespace (provider, explicit import, or a
    // direct child group's export port); they do not require the parent to
    // re-export it.
    function resolveParent(parent, name, trace) {
        if (!parent) return null;
        return resolveLocal(parent, name, trace);
    }

    function resolveExport(group, publicName, trace) {
        if (group.exportCache.hasOwnProperty(publicName)) {
            return group.exportCache[publicName];
        }
        var k = key(group, "export", publicName);
        if (inProgress[k]) {
            throw cycleError(group.scopePath, publicName, trace);
        }
        if (!group.exports.hasOwnProperty(publicName)) return null;
        inProgress[k] = true;
        try {
            var localName = group.exports[publicName];
            var target = resolveLocal(group, localName, trace.concat(publicName));
            if (!target) {
                throw missingExportError(group, publicName, localName);
            }
            group.exportCache[publicName] = target;
            return target;
        } finally {
            delete inProgress[k];
        }
    }

    // Validates and memoizes every local name and every export port.
    function resolveScope(scope) {
        if (!scope.isGroup) return;
        var names = Object.keys(scope.localProviders)
            .concat(Object.keys(scope.imports));
        scope.children.forEach(function (child) {
            if (child.isGroup) {
                Object.keys(child.exports).forEach(function (publicName) {
                    names.push(publicName);
                });
            }
        });
        names.forEach(function (name) {
            if (!resolveLocal(scope, name, [])) {
                // Only possible for imports; providers cannot be absent.
                throw missingImportError(scope, name, scope.imports[name]);
            }
        });
        Object.keys(scope.exports).forEach(function (publicName) {
            resolveExport(scope, publicName, []);
        });
        if (scope === root) {
            scope.children.forEach(function (child) {
                if (child.isGroup) {
                    Object.keys(child.exports).forEach(function (publicName) {
                        if (!resolveExport(child, publicName, [])) {
                            throw missingExportError(child, publicName,
                                child.exports[publicName]);
                        }
                    });
                }
            });
        }
        scope.children.forEach(function (child) {
            if (child.isGroup) resolveScope(child);
        });
    }

    try {
        resolveScope(root);
    } catch (e) {
        throw e;
    }

    // Startup order is built over real leaf plugins.  Group nodes themselves
    // never become start nodes.
    var leaves = [];
    (function collect(scope) {
        scope.plugins.forEach(function (pluginScope) { leaves.push(pluginScope); });
        scope.children.forEach(function (child) {
            if (child.isGroup) collect(child);
        });
    })(root);

    // hub is a builtin only at the config root.  A group gets it only by
    // carrying an explicit `imports: {hub: 'hub'}` (possibly through a chain
    // of enclosing groups).
    function hubVisible(scope) {
        if (!scope || scope.top) return true;
        return scope.imports.hasOwnProperty("hub") && hubVisible(scope.parent);
    }

    function visibleTarget(pluginScope, name) {
        if (name === "hub") {
            if (pluginScope.parent === root) return hubTarget();
            if (!hubVisible(pluginScope.parent)) return null;
            return hubTarget();
        }
        return resolveLocal(pluginScope.parent, name, []);
    }

    leaves.forEach(function (pluginScope) {
        pluginScope.needs = [];
        pluginScope.acceptsHub = pluginScope.parent === root ||
            hubVisible(pluginScope.parent);
        pluginScope.node.consumes.forEach(function (name) {
            var target = visibleTarget(pluginScope, name);
            if (!target) {
                throw missingConsumeError(pluginScope, name);
            }
            if (target.provider) pluginScope.needs.push(target.provider);
        });
    });

    var sorted = [];
    var state = {};
    function visit(pluginScope) {
        if (state[pluginScope.uid] === 2) return;
        if (state[pluginScope.uid] === 1) {
            throw cycleError(pluginScope.scopePath,
                pluginScope.node.provides.join(","),
                pluginScope.node.consumes);
        }
        state[pluginScope.uid] = 1;
        pluginScope.needs.forEach(function (providerScope) {
            visit(providerScope);
        });
        state[pluginScope.uid] = 2;
        sorted.push(pluginScope);
    }

    leaves.forEach(visit);

    var result = {
        root: root,
        scopes: [root].concat(collectAll(root)),
        leaves: leaves,
        sorted: sorted,
        resolveLocal: resolveLocal,
        resolveExport: resolveExport
    };
    root.tree = result;
    root.rootTree = result;
    (function mark(scope) {
        scope.children.forEach(function (child) {
            child.rootTree = result;
            if (child.isGroup && child.children) mark(child);
        });
    })(root);
    return result;

    function collectAll(scope) {
        var out = [];
        scope.children.forEach(function (child) {
            out.push(child);
            if (child.isGroup) out = out.concat(collectAll(child));
        });
        return out;
    }
}

function cycleError(scopePath, name, trace) {
    var err = new Error("Config contains cyclic dependencies\n" +
        "Cyclic service '" + name + "' at group path " + formatPath(scopePath));
    err.groupPath = formatPath(scopePath);
    err.service = name;
    return err;
}

function missingImportError(scope, localName, parentName) {
    var err = new Error("Service '" + localName + "' at group path " +
        formatPath(scope.scopePath) + " imports '" + parentName +
        "', which is not visible in the parent scope");
    err.groupPath = formatPath(scope.scopePath);
    err.service = localName;
    return err;
}

function missingExportError(group, publicName, localName) {
    var err = new Error("Export port '" + publicName + "' at group path " +
        formatPath(group.scopePath) + " refers to '" + localName +
        "', which is not available in the group");
    err.groupPath = formatPath(group.scopePath);
    err.service = publicName;
    return err;
}

function missingConsumeError(pluginScope, name) {
    var err = new Error("Service '" + name + "' consumed at group path " +
        formatPath(pluginScope.scopePath) + " is not visible in that scope");
    err.groupPath = formatPath(pluginScope.scopePath);
    err.service = name;
    return err;
}

// Validates an additional (already normalized) config against the services
// the running app already exposes, without mutating or starting anything.
function checkAdditionalScopes(config, lookup) {
    return buildScopeTree(config, lookup);
}

function rootPublicNames(tree) {
    var names = {};
    Object.keys(tree.root.localProviders).forEach(function (name) { names[name] = true; });
    tree.root.children.forEach(function (child) {
        if (!child.isGroup) return;
        Object.keys(child.exports).forEach(function (name) { names[name] = true; });
    });
    return names;
}

function rootGroupNames(tree) {
    var names = {};
    tree.root.children.forEach(function (child) {
        if (child.isGroup) names[child.groupName] = true;
    });
    return names;
}

function assignPublicAliases(tree) {
    var names = rootPublicNames(tree);
    Object.keys(names).forEach(function (name) {
        var target = tree.resolveLocal(tree.root, name, []);
        if (!target || !target.provider) return;
        var scope = target.provider;
        scope.publicNames = scope.publicNames || {};
        scope.publicNames[target.serviceName] = scope.publicNames[target.serviceName] || [];
        if (scope.publicNames[target.serviceName].indexOf(name) === -1) {
            scope.publicNames[target.serviceName].push(name);
        }
    });
}

function duplicateRootGroupError(name) {
    var err = new Error("Additional config declares root group '" + name +
        "' but the running app already has a root group with that name");
    err.groupPath = name;
    return err;
}

function duplicateServiceError(name) {
    var err = new Error("Additional config would expose service '" + name +
        "', but the running app already exposes that name");
    err.service = name;
    return err;
}

function Architect(config, options) {
    options = options || {};
    var app = this;
    app.config = config;
    app.packages = {};
    app.pluginToPackage = {};

    var isAdditionalMode = !!options.additional;
    var lookup = options.lookup || null;
    var tree = options.tree || buildScopeTree(config, lookup);
    app._tree = tree;
    assignPublicAliases(tree);

    var services = app.services = {
        hub: {
            on: function (name, callback) {
                app.on(name, callback);
            }
        }
    };

    // Services actually registered by leaf plugins, keyed by the plugin scope
    // uid and its local provides name.  This avoids collisions between groups
    // that reuse the same plugin module and service name.
    var registeredServices = {};

    var sortedPlugins = tree.sorted.slice();

    function importsFor(pluginScope) {
        var imports = {};
        var pluginTree = pluginScope.rootTree || tree;
        pluginScope.node.consumes.forEach(function (name) {
            var target;
            if (name === "hub") {
                if (!pluginScope.acceptsHub) throw missingConsumeError(pluginScope, name);
                target = {hub: true};
            } else {
                target = pluginTree.resolveLocal(pluginScope.parent, name, []);
            }
            if (!target) throw missingConsumeError(pluginScope, name);
            if (target.hub) {
                imports[name] = services.hub;
            } else if (target.external) {
                imports[name] = (lookup || function (serviceName) { return services[serviceName]; })(target.serviceName);
            } else if (target.provider) {
                imports[name] = registeredServices[target.provider.uid + "|" + target.serviceName];
            } else {
                throw missingConsumeError(pluginScope, name);
            }
        });
        return imports;
    }

    var destructors = [];
    var recur = 0, callnext, ready;

    function startPlugins(additional) {
        var pluginScope = sortedPlugins.shift();
        if (!pluginScope) {
            ready = true;
            return app.emit(additional ? "ready-additional" : "ready", app);
        }

        var plugin = pluginScope.node;
        var imports = importsFor(pluginScope);

        var m = /^plugins\/([^\/]+)|\/plugins\/[^\/]+\/([^\/]+)/.exec(plugin.packagePath);
        var packageName = m && (m[1] || m[2]);
        if (!app.packages[packageName]) app.packages[packageName] = [];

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
            var given = {};
            plugin.provides.forEach(function (name) {
                if (!provided || !provided.hasOwnProperty(name)) {
                    var err = new Error("Plugin failed to provide " + name + " service. " + JSON.stringify(plugin));
                    err.plugin = plugin;
                    return app.emit("error", err);
                }
                given[name] = provided[name];
                registeredServices[pluginScope.uid + "|" + name] = provided[name];
            });

            var aliases = pluginScope.publicNames || {};
            plugin.provides.forEach(function (localName) {
                if (!given.hasOwnProperty(localName)) return;
                (aliases[localName] || []).forEach(function (publicName) {
                    services[publicName] = given[localName];
                    app.pluginToPackage[publicName] = {
                        path: plugin.packagePath,
                        package: packageName,
                        version: plugin.version,
                        isAdditionalMode: isAdditionalMode,
                        scopePath: (plugin.scopePath || []).slice()
                    };
                    if (app.packages[packageName].indexOf(publicName) === -1) {
                        app.packages[packageName].push(publicName);
                    }
                    app.emit("service", publicName, services[publicName], plugin);
                });
            });

            if (provided && provided.hasOwnProperty("onDestroy"))
                destructors.push(provided.onDestroy);

            app.emit("plugin", plugin, (plugin.scopePath || []).slice());

            if (recur) return (callnext = true);
            startPlugins(additional);
        }
    }

    // Give createApp some time to subscribe to our "ready" event
    (typeof process === "object" ? process.nextTick : setTimeout)(startPlugins);

    this.loadAdditionalPlugins = function(additionalConfig, callback){
        isAdditionalMode = true;

        exports.resolveConfig(additionalConfig, exports.getBasePath() || process.cwd(), function (err, resolvedConfig) {
            if (err) return callback(err);

            var additionalTree;
            try {
                // The additional config sees only services the running app
                // already exposes; it cannot reach old groups' private names.
                additionalTree = buildScopeTree(resolvedConfig, function (name) {
                    return services[name];
                });

                var groups = rootGroupNames(additionalTree);
                Object.keys(groups).forEach(function (name) {
                    if (app._rootGroupNames && app._rootGroupNames[name]) {
                        throw duplicateRootGroupError(name);
                    }
                });
                var publics = rootPublicNames(additionalTree);
                Object.keys(publics).forEach(function (name) {
                    if (services.hasOwnProperty(name)) throw duplicateServiceError(name);
                });
                assignPublicAliases(additionalTree);
            } catch (e) {
                return callback(e);
            }

            app.once(ready ? "ready-additional" : "ready", function(app){
                callback(null, app);
            }); // What about error state?

            var additionalPlugins = additionalTree.sorted.slice();
            // Record this tree's root group names so later loads reject
            // duplicate root group names.
            var additionalGroups = rootGroupNames(additionalTree);
            Object.keys(additionalGroups).forEach(function (name) {
                app._rootGroupNames[name] = true;
            });
            if (ready) {
                sortedPlugins = additionalPlugins;
                startPlugins(true);
            } else {
                additionalPlugins.forEach(function (scope) {
                    sortedPlugins.push(scope);
                });
            }
        });
    }

    app._rootGroupNames = rootGroupNames(tree);
    app._rootServiceNames = rootPublicNames(tree);

    this.destroy = function() {
        destructors.forEach(function (destroy) {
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
        if (!normalizeConfigSync) {
            throw new Error("createApp is only available in Node.js");
        }
        // Normalize into fresh objects so that neither the caller's config
        // objects nor previously resolved ones are polluted by another
        // instance's scope paths.
        var base = (typeof exports.getBasePath === "function" && exports.getBasePath()) ||
            process.cwd();
        var normalized = normalizeConfigSync(config, base);
        app = new Architect(normalized);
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
