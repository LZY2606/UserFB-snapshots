import { compile } from './compile';
import { compileRule } from './hash';
import { createStyled } from '../styled';

/**
 * Id of the per-target stylesheet owned by style scopes. It is intentionally
 * distinct from goober's legacy `#_goober` sheet so scope commits never
 * rewrite rules produced by the traditional `css`/`glob`/`styled` path and
 * disposing a scope never touches external or legacy styles.
 */
const SCOPE_SHEET_ID = '_goober_scope';

/**
 * Per-target registry. Keyed by the Document or ShadowRoot passed to
 * createStyleScope, so different roots (and different documents) keep
 * independent rule sets, order and physical sheets.
 *
 * records: className -> { css, owners: Set<scopeState> }
 * order:   active classNames in their canonical first-entry sheet order.
 */
const registries = new WeakMap();

function getRegistry(target) {
    let registry = registries.get(target);
    if (!registry) {
        registry = {
            target,
            records: new Map(),
            order: [],
            style: null,
            text: null
        };
        registries.set(target, registry);
    }
    return registry;
}

/**
 * Creates (once per registry) the physical <style> element that backs all
 * scopes sharing the same target.
 */
function ensureStyle(registry) {
    if (registry.style) return registry.style;

    // A Document node has no ownerDocument; a ShadowRoot does.
    let doc = registry.target.ownerDocument || registry.target;
    let style = doc.createElement('style');
    style.id = SCOPE_SHEET_ID;

    // Honor a CSP nonce the same way the legacy sheet does.
    let nonce = doc.defaultView && doc.defaultView.__nonce__;
    if (nonce) style.nonce = nonce;

    // goober keeps a text node as the sheet handle and mutates its `data`.
    style.textContent = ' ';

    // Documents mount in <head>; ShadowRoots are their own mount root.
    let mount = registry.target.head || registry.target;
    mount.appendChild(style);

    registry.style = style;
    registry.text = style.firstChild;
    return style;
}

/**
 * Rebuilds the physical sheet text from the canonical ordered record list.
 * Because the sheet is owned exclusively by the scope registry, a full
 * rewrite is safe and makes removal/ordering exact. When no rule remains the
 * element is detached so the target is left as it was.
 */
function writeRegistry(registry) {
    if (registry.order.length === 0) {
        if (registry.style) {
            if (registry.style.parentNode) {
                registry.style.parentNode.removeChild(registry.style);
            }
            registry.style = null;
            registry.text = null;
        }
        return;
    }

    ensureStyle(registry);

    let cssText = '';
    for (let i = 0; i < registry.order.length; i++) {
        let record = registry.records.get(registry.order[i]);
        if (record) cssText += record.css;
    }
    registry.text.data = cssText;
}

/**
 * Reconciles one scope's freshly collected round against the target
 * registry. The round is the complete new ownership set for the scope:
 * rules the scope no longer generates lose that owner; rules still shared by
 * another scope stay; a rule whose last owner leaves is removed entirely and
 * can only re-enter as a brand new rule (appended/prepended by its call
 * semantics). Existing records never change position, so stable cascade
 * order survives re-renders and extra owners.
 */
function commitRound(state, round) {
    let registry = getRegistry(state.target);
    let nextIds = Array.from(round.rules.keys());
    let nextSet = new Set(nextIds);

    // Drop ownership of the previous round's rules that are absent now.
    for (let id of state.committedIds) {
        if (nextSet.has(id)) continue;
        let record = registry.records.get(id);
        if (!record) continue;
        record.owners.delete(state);
        if (record.owners.size === 0) {
            registry.records.delete(id);
            let index = registry.order.indexOf(id);
            if (index !== -1) registry.order.splice(index, 1);
        }
    }

    // Add the new round's rules and ownership. New ids enter the order at
    // first entry; the `prepend` flag reproduces goober's styled-inheritance
    // prepend behavior (a base class generated through a nested pragma call
    // must precede the derived class).
    for (let id of nextIds) {
        let rule = round.rules.get(id);
        let record = registry.records.get(id);
        if (!record) {
            record = { css: rule.css, owners: new Set() };
            registry.records.set(id, record);
            if (rule.prepend) registry.order.unshift(id);
            else registry.order.push(id);
        }
        record.owners.add(state);
    }

    state.committedIds = nextSet;
    writeRegistry(registry);
}

/**
 * Releases every rule owned by a scope (dispose). Shared rules survive as
 * long as another scope on the same target owns them.
 */
function releaseScope(state) {
    let registry = getRegistry(state.target);
    for (let id of state.committedIds) {
        let record = registry.records.get(id);
        if (!record) continue;
        record.owners.delete(state);
        if (record.owners.size === 0) {
            registry.records.delete(id);
            let index = registry.order.indexOf(id);
            if (index !== -1) registry.order.splice(index, 1);
        }
    }
    state.committedIds = new Set();
    writeRegistry(registry);
}

/**
 * Builds the scope-local css/keyframes function. It mirrors the context
 * handling of `src/css.js` (tagged templates, arrays, function interpolations
 * and `ctx.p` props) but routes the compiled rule into the active synchronous
 * round instead of touching a sheet directly.
 */
function createScopeCss(state) {
    return function scopeCss(val, ...defs) {
        // Sloppy/direct calls get a plain context; styled calls apply `_ctx`.
        let ctx = this && !this.Object ? this : {};

        if (state.disposed) {
            throw new Error('createStyleScope: cannot generate styles on a disposed scope');
        }

        let round = state.round;
        if (!round) {
            throw new Error(
                'createStyleScope: css/keyframes rule generation must happen inside the owning scope\'s synchronous render(fn)'
            );
        }

        // Same compilation input handling as the legacy css entry.
        let _val = val && val.call ? val(ctx.p) : val;

        let compiled = _val.unshift
            ? _val.raw
                ? // Tagged templates go through the existing compile chain,
                  // including interpolation functions and styled component refs.
                  compile(_val, defs, ctx.p)
                : // Regular arrays
                  Object.assign(
                      {},
                      ..._val.map((i) => (i && i.call ? i(ctx.p) : i))
                  )
            : _val;

        // Reuse goober's stable hash + parse (and the configured prefixer).
        let { className, parsed } = compileRule(compiled, ctx.k === 1, false);

        // Dedup within a round: repeated generation of the same stable id is
        // held only once. Keep the prepend intent from the first occurrence.
        if (!round.rules.has(className)) {
            round.rules.set(className, { css: parsed, prepend: Boolean(ctx.o) });
        }

        return className;
    };
}

/**
 * Creates a transactional, reference-counted style scope bound to a
 * Document or ShadowRoot.
 *
 * Returned API:
 *  - css/keyframes: same call signatures as the global goober entries, but
 *    rules are staged into the scope's current `render` round.
 *  - styled: same factory as the global `styled` (theme hook, prefixer,
 *    inheritance and pragma behavior included); components may be defined
 *    early, but invoking them must happen inside the owning render.
 *  - render(fn): runs `fn` synchronously, collects the round's rules and
 *    atomically replaces the scope's previous ownership set on success.
 *    Returns `fn`'s return value. Throws (with the original error) and keeps
 *    the previous committed set when fn or a style function throws; a
 *    thenable return is a TypeError that aborts the round.
 *  - dispose(): releases the scope's ownership; idempotent. All other methods
 *    throw afterwards. Disposing inside a render throws before any change.
 *
 * @param {Document|ShadowRoot} target current document or a shadow root
 * @returns {{css: Function, keyframes: Function, styled: Function, render: Function, dispose: Function}}
 */
export function createStyleScope(target) {
    if (
        !target ||
        typeof target !== 'object' ||
        typeof target.appendChild !== 'function' ||
        typeof target.querySelector !== 'function'
    ) {
        throw new TypeError(
            'createStyleScope(target): target must be the current Document or a ShadowRoot'
        );
    }

    // Touch the registry so the target owns its independent rule space.
    getRegistry(target);

    let state = {
        target,
        disposed: false,
        // The active synchronous round, or null between renders.
        round: null,
        // Class names currently committed as this scope's ownership set.
        committedIds: new Set()
    };

    let scopeCss = createScopeCss(state);
    let scopeStyledFactory = createStyled(scopeCss);

    let api = {
        css(val, ...defs) {
            return scopeCss.call({}, val, ...defs);
        },

        keyframes(val, ...defs) {
            // Mirrors `css.bind({ k: 1 })` for the legacy keyframes entry.
            return scopeCss.call({ k: 1 }, val, ...defs);
        },

        styled(tag, forwardRef) {
            if (state.disposed) {
                throw new Error('createStyleScope: cannot create styled components on a disposed scope');
            }
            // Preserve the factory's `this` context semantics (bound targets,
            // g flags) while routing every generated rule through this scope.
            return scopeStyledFactory.call(api, tag, forwardRef);
        },

        render(fn) {
            if (state.disposed) {
                throw new Error('createStyleScope: cannot render on a disposed scope');
            }
            if (typeof fn !== 'function') {
                throw new TypeError('createStyleScope: render(fn) expects a function');
            }
            if (state.round) {
                // Same-scope recursion would mix two staging contexts; fail
                // before touching any state.
                throw new Error('createStyleScope: render() cannot be nested on the same scope');
            }

            let round = { rules: new Map() };
            state.round = round;

            let result;
            try {
                result = fn();
            } catch (error) {
                // Abort the failed round: its staged rules never reach the
                // registry or the page; the previous committed set stays.
                state.round = null;
                throw error;
            }

            // Never follow async work: a thenable result cannot be committed
            // to a synchronous round. Abort and report a TypeError.
            if (
                result !== null &&
                (typeof result === 'object' || typeof result === 'function') &&
                typeof result.then === 'function'
            ) {
                state.round = null;
                throw new TypeError(
                    'createStyleScope: render callback must return a synchronous value; returning a thenable is not supported'
                );
            }

            try {
                commitRound(state, round);
            } finally {
                state.round = null;
            }

            return result;
        },

        dispose() {
            if (state.disposed) return;
            if (state.round) {
                // Disposing from within the scope's own render would mutate
                // ownership mid-round; refuse before changing anything.
                throw new Error('createStyleScope: dispose() cannot be called inside a render callback');
            }
            state.disposed = true;
            releaseScope(state);
        }
    };

    return api;
}
