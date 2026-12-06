import { css } from '../css';
import { styled } from '../styled';

/**
 * Style element owned by the scope machinery. Legacy css/glob keeps using
 * the plain `#_goober` element, so disposing a scope can never touch it.
 */
const SCOPE_SHEET_ID = '_goober-scope';

/**
 * Per-target registry state:
 *  rules: physical rule text -> { css, owners: Set<scopeToken> }
 * The Map's insertion order is the first-seen order of every live rule.
 */
const targetStates = new WeakMap();

// Stack of synchronous render() frames: { token, collected: Set<cssText> }
const renderStack = [];

const getState = (target) => {
    let state = targetStates.get(target);
    if (!state) targetStates.set(target, (state = { rules: new Map() }));
    return state;
};

const isThenable = (value) =>
    value != null &&
    (typeof value === 'object' || typeof value === 'function') &&
    typeof value.then === 'function';

const getScopeSheet = (target, create) => {
    let el = target.querySelector('#' + SCOPE_SHEET_ID);
    if (!el && create) {
        const doc = target.ownerDocument || target;
        el = doc.createElement('style');
        el.id = SCOPE_SHEET_ID;
        // Match goober's getSheet() CSP behaviour when a nonce is configured.
        if (typeof window != 'undefined' && window.__nonce__) el.nonce = window.__nonce__;
        // Documents hang the sheet off <head>, ShadowRoots off themselves.
        (target.head || target).appendChild(el);
    }
    return el;
};

// Rebuilds the physical sheet from registry order. Only scope-owned text is
// ever written here, so legacy rules are structurally out of reach.
const syncSheet = (target, state) => {
    if (state.rules.size === 0) {
        const empty = getScopeSheet(target, false);
        if (empty) empty.remove();
        return;
    }
    const el = getScopeSheet(target, true);
    el.textContent = [...state.rules.values()].map((entry) => entry.css).join('');
};

/**
 * Creates an isolated style scope bound to a Document or ShadowRoot.
 * Rules generated through the returned css/keyframes/styled only become
 * visible while committed by a synchronous render(), are reference counted
 * across scopes sharing the same target and disappear once their last owner
 * leaves.
 * @param {Document|ShadowRoot} target
 */
export let createStyleScope = (target) => {
    if (
        !target ||
        typeof target.querySelector !== 'function' ||
        typeof target.appendChild !== 'function'
    ) {
        throw new TypeError('createStyleScope expects a Document or ShadowRoot');
    }

    const state = getState(target);
    const token = { disposed: false };

    // Sink handed to the compile chain in place of a goober sheet. The
    // existing getSheet() probes its target for a #_goober element, so the
    // fake element answers that probe and hands the sink straight back.
    // update() then routes through __gooberSink (see core/update.js), so the
    // round's staging frame captures every generated rule and the append
    // flag styled() sets for class composition.
    const sink = {
        __gooberSink: true,
        querySelector() {
            return { firstChild: sink, parentNode: sink };
        },
        appendChild() {
            throw new Error('goober style scope sink must never be mounted');
        },
        __gooberSink(cssText, append) {
            if (token.disposed) throw new Error('goober style scope has been disposed');

            let frame = null;
            for (let i = renderStack.length - 1; i >= 0; i--) {
                if (renderStack[i].token === token) {
                    frame = renderStack[i];
                    break;
                }
            }
            if (!frame) {
                throw new Error(
                    'goober style scope: css/keyframes/styled rules can only be generated inside render()'
                );
            }

            frame.collected.add(cssText);
            if (append) frame.prepend.add(cssText);
        }
    };

    const ctx = { target: sink };
    // keyframes is css with the k flag on its context; rebinding the already
    // bound exported keyframes would be ignored, so bind css directly.
    const keyframesCtx = Object.create(ctx);
    keyframesCtx.k = 1;

    const isActive = () => renderStack.some((frame) => frame.token === token);
    const ensureAlive = () => {
        if (token.disposed) throw new Error('goober style scope has been disposed');
    };

    const scope = {
        css(...args) {
            ensureAlive();
            return css.apply(ctx, args);
        },

        keyframes(...args) {
            ensureAlive();
            return css.apply(keyframesCtx, args);
        },

        styled(...args) {
            ensureAlive();
            return styled.apply(ctx, args);
        },

        render(fn) {
            ensureAlive();
            if (isActive()) {
                throw new Error('goober style scope: render() cannot be called recursively');
            }

            const frame = { token, collected: new Set(), prepend: new Set() };
            renderStack.push(frame);
            let result;
            try {
                result = fn();
                if (isThenable(result)) {
                    throw new TypeError('goober style scope: render() callback returned a thenable');
                }
            } finally {
                renderStack.pop();
            }

            // Drop ownership of rules this round did not generate. Rules kept
            // by another owner stay in place and keep their first-seen slot.
            for (const [cssText, entry] of state.rules) {
                if (
                    !frame.collected.has(cssText) &&
                    entry.owners.delete(token) &&
                    entry.owners.size === 0
                ) {
                    state.rules.delete(cssText);
                }
            }

            // Register this round's rules.
            const fresh = [];
            for (const cssText of frame.collected) {
                let entry = state.rules.get(cssText);
                if (!entry) {
                    entry = { css: cssText, owners: new Set() };
                    state.rules.set(cssText, entry);
                    fresh.push(cssText);
                }
                entry.owners.add(token);
            }

            // styled() composition marks inherited/base rules with the
            // append flag so they must sit ahead of the extending rule.
            // Only brand-new rules of this round are reordered: rules that
            // already live keep their first-seen slot.
            if (fresh.length) {
                const freshSet = new Set(fresh);
                const entries = [...state.rules.entries()];
                const freshEntries = entries.filter(([cssText]) => freshSet.has(cssText));
                const keptEntries = entries.filter(([cssText]) => !freshSet.has(cssText));
                const toFront = freshEntries.filter(([cssText]) => frame.prepend.has(cssText));
                const toBack = freshEntries.filter(([cssText]) => !frame.prepend.has(cssText));
                state.rules = new Map([...toFront, ...keptEntries, ...toBack]);
            }

            syncSheet(target, state);
            return result;
        },

        dispose() {
            // Fail before touching any state so a render() calling dispose()
            // on itself keeps its previous round fully intact.
            if (isActive()) {
                throw new Error('goober style scope: dispose() is not allowed inside render()');
            }
            if (token.disposed) return;
            token.disposed = true;

            for (const [cssText, entry] of state.rules) {
                if (entry.owners.delete(token) && entry.owners.size === 0) {
                    state.rules.delete(cssText);
                }
            }
            syncSheet(target, state);
        }
    };

    return scope;
};
