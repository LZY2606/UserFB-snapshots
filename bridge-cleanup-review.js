/*
  Static review of bridge resource cleanup in generated local callbacks.

  Generated local JavaScript callbacks borrow one temporary native
  resource through a configured C bridge call and are expected to hand
  it back through the configured release call on every exit.  This
  module reviews an ESTree callback body with estraverse without
  executing JavaScript or any bridge call.  The report names the AST
  path that establishes the return obligation, the exits that may leak
  or double-release the resource (first such exit first), and the
  positions that cannot be analysed.

  The call configuration declares the normal and the failure effect of
  each recognised call:

    {
      acquire:      { callee: 'bridgeBorrow', success: 'acquire', failure: 'throw' },
      release:      { callee: 'bridgeReturn', success: 'release', failure: 'none' },
      placeholders: [{ callee: 'asyncStep',   success: 'none',    failure: 'throw' }]
    }

  A failed acquire establishes no obligation, a failed release keeps
  the obligation open, and plain async placeholder calls never
  transfer the resource.  Supported control flow: if/else, return,
  throw, try/finally and await success/rejection; normal fallthrough
  counts as an exit.  An exit inside try runs the finally clause
  first, and a return or throw inside finally replaces the original
  exit.  Exits are deduplicated by exit point and reason, and a
  release on one path never excuses another path that still holds the
  resource.

  While the resource is held, undeclared possibly-throwing effects,
  duplicate bindings, aliases, loops and unsupported catch clauses are
  reported as unknown.  Statements after the resource was released
  keep the usual AST traversal behaviour.
*/
'use strict';

const estraverse = require('./estraverse');

const NONE = 'none';         // no return obligation yet
const HELD = 'held';         // resource borrowed, return obligation open
const RELEASED = 'released'; // resource returned, obligation discharged

const SUCCESS_EFFECTS = ['acquire', 'release', 'none'];
const FAILURE_EFFECTS = ['none', 'throw'];

function isFunctionNode(node) {
    return node.type === 'FunctionExpression' ||
        node.type === 'ArrowFunctionExpression' ||
        node.type === 'FunctionDeclaration';
}

// Dotted name of a callee, e.g. 'bridge.returnResource'; null when the
// callee is not a static name.
function calleeName(node) {
    var object, property;
    if (!node) {
        return null;
    }
    if (node.type === 'Identifier') {
        return node.name;
    }
    if (node.type === 'MemberExpression' && !node.computed) {
        object = calleeName(node.object);
        property = calleeName(node.property);
        if (object !== null && property !== null) {
            return object + '.' + property;
        }
    }
    return null;
}

function normalizeCall(decl, defaults, role) {
    var call = Object.assign({}, defaults, decl);
    if (typeof call.callee !== 'string' || call.callee.length === 0) {
        throw new TypeError('bridge-cleanup-review: ' + role + ' call needs a callee name');
    }
    if (SUCCESS_EFFECTS.indexOf(call.success) < 0) {
        throw new TypeError('bridge-cleanup-review: ' + role + ' call has unknown success effect ' + call.success);
    }
    if (FAILURE_EFFECTS.indexOf(call.failure) < 0) {
        throw new TypeError('bridge-cleanup-review: ' + role + ' call has unknown failure effect ' + call.failure);
    }
    return call;
}

function normalizeConfig(config) {
    var placeholders, list, decl, i;
    if (!config || typeof config !== 'object') {
        throw new TypeError('bridge-cleanup-review: config object required');
    }
    placeholders = new Map();
    list = config.placeholders || [];
    for (i = 0; i < list.length; ++i) {
        decl = normalizeCall(list[i], { success: 'none', failure: 'throw' }, 'placeholder');
        placeholders.set(decl.callee, decl);
    }
    return {
        acquire: normalizeCall(config.acquire, { success: 'acquire', failure: 'none' }, 'acquire'),
        release: normalizeCall(config.release, { success: 'release', failure: 'none' }, 'release'),
        placeholders: placeholders
    };
}

// Review one callback.  `callbackNode` is an ESTree function node; all
// reported paths are relative to it.  Returns {
//   resource:   tracked local const name (or null),
//   obligation: { path, binding } of the acquire call (or null),
//   findings:   [{ kind: 'leak' | 'double-release' | 'unknown', path, reason, exit? }],
//   exits:      [{ kind: 'return' | 'throw' | 'fallthrough' | 'await-rejection' | 'call-failure', path, status }],
//   clean:      true when no finding was reported
// }.
function reviewCallback(config, callbackNode) {
    var cfg, pathMap, bindings, tracked, extraBindings, resourceName,
        findings, findingKeys, exits, exitKeys, result, topLevel, i;

    cfg = normalizeConfig(config);

    if (!callbackNode || !isFunctionNode(callbackNode) || !callbackNode.body) {
        throw new TypeError('bridge-cleanup-review: an ESTree function node is required');
    }

    findings = [];
    findingKeys = new Set();
    exits = [];
    exitKeys = new Set();
    result = { resource: null, obligation: null, findings: findings, exits: exits, clean: false };

    // AST path of every node, relative to the callback root.
    pathMap = new Map();
    estraverse.traverse(callbackNode, {
        enter: function (node) {
            pathMap.set(node, this.path() || []);
        }
    });

    function pathOf(node) {
        return pathMap.get(node) || [];
    }

    function addFinding(kind, node, reason, extra) {
        var path = pathOf(node),
            key = kind + '|' + reason + '|' + JSON.stringify(path);
        if (findingKeys.has(key)) {
            return;
        }
        findingKeys.add(key);
        findings.push(Object.assign({ kind: kind, path: path, reason: reason }, extra));
    }

    function addExit(kind, node, state) {
        var path = pathOf(node),
            key = kind + '|' + state.status + '|' + JSON.stringify(path);
        if (!exitKeys.has(key)) {
            exitKeys.add(key);
            exits.push({ kind: kind, path: path, status: state.status });
        }
        if (state.status === HELD) {
            addFinding('leak', node, 'resource-held-at-' + kind, { exit: kind });
        }
    }

    // Locate the single local const that directly saves the acquired
    // resource; nested callbacks are separate units of analysis.
    bindings = [];
    estraverse.traverse(callbackNode, {
        enter: function (node, parent) {
            if (node !== callbackNode && isFunctionNode(node)) {
                this.skip();
                return;
            }
            if (node.type === 'VariableDeclarator' &&
                    parent && parent.type === 'VariableDeclaration' && parent.kind === 'const' &&
                    node.init && node.init.type === 'CallExpression' &&
                    calleeName(node.init.callee) === cfg.acquire.callee) {
                bindings.push(node);
            }
        }
    });

    function finalize() {
        result.clean = findings.length === 0;
        return result;
    }

    if (bindings.length === 0) {
        addFinding('unknown', callbackNode, 'resource-binding-not-found');
        return finalize();
    }
    tracked = bindings[0];
    extraBindings = new Set();
    for (i = 1; i < bindings.length; ++i) {
        extraBindings.add(bindings[i]);
        addFinding('unknown', bindings[i], 'duplicate-binding');
    }
    resourceName = tracked.id && tracked.id.type === 'Identifier' ? tracked.id.name : null;
    if (resourceName === null) {
        addFinding('unknown', tracked, 'resource-binding-not-found');
        return finalize();
    }
    result.resource = resourceName;
    result.obligation = { path: pathOf(tracked.init), binding: pathOf(tracked) };

    function referencesResource(node) {
        var found = false;
        estraverse.traverse(node, {
            enter: function (n) {
                if (n.type === 'Identifier' && n.name === resourceName) {
                    found = true;
                    this['break']();
                }
            }
        });
        return found;
    }

    // Ordered effects of one expression, in traversal (evaluation) order.
    function collectEffects(root) {
        var effects = [];
        estraverse.traverse(root, {
            enter: function (node) {
                var name;
                switch (node.type) {
                case 'AwaitExpression':
                    effects.push({ type: 'await', node: node });
                    this.skip();
                    return;
                case 'CallExpression':
                    name = calleeName(node.callee);
                    effects.push({ type: 'call', node: node, name: name });
                    if (name === cfg.release.callee) {
                        // The release argument is validated by the
                        // release effect itself, not scanned as a use.
                        this.skip();
                    }
                    return;
                case 'FunctionExpression':
                case 'ArrowFunctionExpression':
                    effects.push({ type: 'closure', node: node, captures: referencesResource(node) });
                    this.skip();
                    return;
                case 'Identifier':
                    if (node.name === resourceName) {
                        effects.push({ type: 'ref', node: node });
                    }
                    return;
                default:
                    return;
                }
            }
        });
        return effects;
    }

    function dedupeStates(states) {
        var seen = new Set(), out = [], i, state;
        for (i = 0; i < states.length; ++i) {
            state = states[i];
            if (!seen.has(state.status)) {
                seen.add(state.status);
                out.push(state);
            }
        }
        return out;
    }

    // Apply one declared or undeclared call to a single path state.
    // Returns the continuing states; failure exits are appended.
    function applyCallEffect(node, name, state, exits) {
        var args, valid;
        if (name === cfg.acquire.callee) {
            // A second acquire call breaks the one-resource model.
            addFinding('unknown', node, 'unsupported-acquire');
            return [state];
        }
        if (name === cfg.release.callee) {
            args = node.arguments;
            valid = args.length === 1 && args[0].type === 'Identifier' && args[0].name === resourceName;
            if (!valid) {
                if (state.status === HELD) {
                    addFinding('unknown', node, 'release-argument');
                }
                return [state];
            }
            if (state.status === RELEASED) {
                addFinding('double-release', node, 'already-released');
            } else if (state.status === NONE) {
                addFinding('double-release', node, 'no-obligation');
            }
            if (cfg.release.failure === 'throw') {
                // A failed release keeps the obligation open.
                exits.push({ kind: 'call-failure', node: node, state: state });
            }
            return [cfg.release.success === 'release' ? { status: RELEASED } : state];
        }
        if (cfg.placeholders.has(name)) {
            // Plain async placeholder calls never transfer the resource;
            // an unawaited rejection is unobservable here.
            return [state];
        }
        if (state.status === HELD) {
            addFinding('unknown', node, 'undeclared-effect');
        }
        return [state];
    }

    function applyAwaitEffect(node, state, exits) {
        var argument = node.argument, name, placeholder;
        if (argument && argument.type === 'CallExpression') {
            name = calleeName(argument.callee);
            if (cfg.placeholders.has(name)) {
                placeholder = cfg.placeholders.get(name);
                if (placeholder.failure === 'throw') {
                    exits.push({ kind: 'await-rejection', node: node, state: state });
                }
                return [state];
            }
            if (name === cfg.acquire.callee || name === cfg.release.callee) {
                return applyCallEffect(argument, name, state, exits);
            }
            if (state.status === HELD) {
                addFinding('unknown', node, 'undeclared-effect');
            }
            return [state];
        }
        if (state.status === HELD) {
            addFinding('unknown', node, 'unsupported-await');
        }
        return [state];
    }

    function applyEffects(effects, states) {
        var exits = [], current = states, i, j, effect, state, next;
        for (i = 0; i < effects.length; ++i) {
            effect = effects[i];
            next = [];
            for (j = 0; j < current.length; ++j) {
                state = current[j];
                switch (effect.type) {
                case 'call':
                    next.push.apply(next, applyCallEffect(effect.node, effect.name, state, exits));
                    break;
                case 'await':
                    next.push.apply(next, applyAwaitEffect(effect.node, state, exits));
                    break;
                case 'ref':
                    if (state.status === HELD) {
                        addFinding('unknown', effect.node, 'alias');
                    }
                    next.push(state);
                    break;
                case 'closure':
                    if (effect.captures && state.status === HELD) {
                        addFinding('unknown', effect.node, 'closure-capture');
                    }
                    next.push(state);
                    break;
                default:
                    next.push(state);
                    break;
                }
            }
            current = dedupeStates(next);
        }
        return { through: current, exits: exits };
    }

    function execVariableDeclaration(stmt, states) {
        var exits = [], current = states, i, j, decl, argEffects, r, next, state;
        for (i = 0; i < stmt.declarations.length; ++i) {
            decl = stmt.declarations[i];
            if (decl === tracked) {
                // The single const that saves the borrowed resource.
                argEffects = [];
                for (j = 0; j < decl.init.arguments.length; ++j) {
                    argEffects.push.apply(argEffects, collectEffects(decl.init.arguments[j]));
                }
                r = applyEffects(argEffects, current);
                exits.push.apply(exits, r.exits);
                next = [];
                for (j = 0; j < r.through.length; ++j) {
                    state = r.through[j];
                    if (cfg.acquire.failure === 'throw') {
                        // A failed acquire establishes no obligation.
                        exits.push({ kind: 'call-failure', node: decl.init, state: state });
                    }
                    next.push(cfg.acquire.success === 'acquire' ? { status: HELD } : state);
                }
                current = dedupeStates(next);
                continue;
            }
            if (extraBindings.has(decl)) {
                continue; // already reported as a duplicate binding
            }
            if (decl.id && decl.id.type === 'Identifier' && decl.id.name === resourceName) {
                for (j = 0; j < current.length; ++j) {
                    if (current[j].status === HELD) {
                        addFinding('unknown', decl, 'duplicate-binding');
                    }
                }
            }
            if (decl.init) {
                r = applyEffects(collectEffects(decl.init), current);
                exits.push.apply(exits, r.exits);
                current = r.through;
            }
        }
        return { through: current, exits: exits };
    }

    function execStatements(stmts, states) {
        var exits = [], current = dedupeStates(states), i, r;
        for (i = 0; i < stmts.length; ++i) {
            if (current.length === 0) {
                break;
            }
            r = execStatement(stmts[i], current);
            current = dedupeStates(r.through);
            exits.push.apply(exits, r.exits);
        }
        return { through: current, exits: exits };
    }

    function execTry(stmt, states) {
        var inner, through, exits, fall, i, j, exit, r;
        if (stmt.handler) {
            for (i = 0; i < states.length; ++i) {
                if (states[i].status === HELD) {
                    addFinding('unknown', stmt.handler, 'unsupported-catch');
                }
            }
        }
        inner = execStatement(stmt.block, states);
        if (!stmt.finalizer) {
            return inner;
        }
        through = [];
        exits = [];
        // Normal completion of try runs the finally clause too.
        fall = execStatement(stmt.finalizer, inner.through);
        through.push.apply(through, fall.through);
        exits.push.apply(exits, fall.exits);
        // Every exit inside try runs the finally clause first; a return
        // or throw inside finally replaces the original exit.
        for (i = 0; i < inner.exits.length; ++i) {
            exit = inner.exits[i];
            r = execStatement(stmt.finalizer, [exit.state]);
            exits.push.apply(exits, r.exits);
            for (j = 0; j < r.through.length; ++j) {
                exits.push({ kind: exit.kind, node: exit.node, state: r.through[j] });
            }
        }
        return { through: dedupeStates(through), exits: exits };
    }

    function execStatement(stmt, states) {
        var r, exits, cons, alt, i;
        switch (stmt.type) {
        case 'VariableDeclaration':
            return execVariableDeclaration(stmt, states);
        case 'ExpressionStatement':
            return applyEffects(collectEffects(stmt.expression), states);
        case 'ReturnStatement':
            r = stmt.argument ? applyEffects(collectEffects(stmt.argument), states) : { through: states, exits: [] };
            exits = r.exits.slice();
            for (i = 0; i < r.through.length; ++i) {
                exits.push({ kind: 'return', node: stmt, state: r.through[i] });
            }
            return { through: [], exits: exits };
        case 'ThrowStatement':
            r = stmt.argument ? applyEffects(collectEffects(stmt.argument), states) : { through: states, exits: [] };
            exits = r.exits.slice();
            for (i = 0; i < r.through.length; ++i) {
                exits.push({ kind: 'throw', node: stmt, state: r.through[i] });
            }
            return { through: [], exits: exits };
        case 'IfStatement':
            r = applyEffects(collectEffects(stmt.test), states);
            exits = r.exits.slice();
            cons = execStatement(stmt.consequent, r.through);
            alt = stmt.alternate ? execStatement(stmt.alternate, r.through) : { through: r.through, exits: [] };
            return {
                through: dedupeStates(cons.through.concat(alt.through)),
                exits: exits.concat(cons.exits, alt.exits)
            };
        case 'BlockStatement':
            return execStatements(stmt.body, states);
        case 'TryStatement':
            return execTry(stmt, states);
        case 'ForStatement':
        case 'ForInStatement':
        case 'ForOfStatement':
        case 'WhileStatement':
        case 'DoWhileStatement':
            for (i = 0; i < states.length; ++i) {
                if (states[i].status === HELD) {
                    addFinding('unknown', stmt, 'loop');
                }
            }
            return { through: states, exits: [] };
        case 'FunctionDeclaration':
            if (referencesResource(stmt)) {
                for (i = 0; i < states.length; ++i) {
                    if (states[i].status === HELD) {
                        addFinding('unknown', stmt, 'closure-capture');
                    }
                }
            }
            return { through: states, exits: [] };
        case 'EmptyStatement':
            return { through: states, exits: [] };
        default:
            for (i = 0; i < states.length; ++i) {
                if (states[i].status === HELD) {
                    addFinding('unknown', stmt, 'unsupported-statement');
                }
            }
            return { through: states, exits: [] };
        }
    }

    if (callbackNode.body.type === 'BlockStatement') {
        topLevel = execStatements(callbackNode.body.body, [{ status: NONE }]);
    } else {
        // Expression-bodied arrow: an implicit return of the expression.
        topLevel = applyEffects(collectEffects(callbackNode.body), [{ status: NONE }]);
        for (i = 0; i < topLevel.through.length; ++i) {
            topLevel.exits.push({ kind: 'return', node: callbackNode.body, state: topLevel.through[i] });
        }
        topLevel.through = [];
    }

    for (i = 0; i < topLevel.exits.length; ++i) {
        addExit(topLevel.exits[i].kind, topLevel.exits[i].node, topLevel.exits[i].state);
    }
    for (i = 0; i < topLevel.through.length; ++i) {
        addExit('fallthrough', callbackNode.body, topLevel.through[i]);
    }
    return finalize();
}

module.exports = { reviewCallback: reviewCallback };
