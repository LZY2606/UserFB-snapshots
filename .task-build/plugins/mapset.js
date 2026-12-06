// types only!
import { DRAFT_STATE, getCurrentScope, latest, isDraftable, createProxy, loadPlugin, markChanged, die, each, getValue, PluginMapSet, handleCrossReference } from "../internal";
// Feature-detect `Iterator.from` (added in ES2025) without augmenting the
// global scope. Declaring `var Iterator` in a `declare global` block leaks a
// conflicting global variable into the bundled `.d.ts` (TS2403 when compiled
// against the ESNext lib). We cast via `globalThis` to satisfy the type checker
// while keeping the runtime feature detect accurate. (#1273)
const _globalIterator = globalThis.Iterator;
const hasIteratorFrom = typeof _globalIterator?.from === "function";
export function enableMapSet() {
    class DraftMap extends Map {
        [DRAFT_STATE];
        constructor(target, parent) {
            super();
            this[DRAFT_STATE] = {
                type_: 2 /* ArchType.Map */,
                parent_: parent,
                scope_: parent ? parent.scope_ : getCurrentScope(),
                modified_: false,
                finalized_: false,
                copy_: undefined,
                assigned_: undefined,
                base_: target,
                draft_: this,
                isManual_: false,
                revoked_: false,
                callbacks_: []
            };
        }
        get size() {
            const state = this[DRAFT_STATE];
            assertUnrevoked(state);
            return latest(state).size;
        }
        has(key) {
            const state = this[DRAFT_STATE];
            assertUnrevoked(state);
            return latest(state).has(key);
        }
        set(key, value) {
            const state = this[DRAFT_STATE];
            assertUnrevoked(state);
            if (!latest(state).has(key) || latest(state).get(key) !== value) {
                prepareMapCopy(state);
                markChanged(state);
                state.assigned_.set(key, true);
                state.copy_.set(key, value);
                state.assigned_.set(key, true);
                handleCrossReference(state, key, value);
            }
            return this;
        }
        delete(key) {
            if (!this.has(key)) {
                return false;
            }
            const state = this[DRAFT_STATE];
            assertUnrevoked(state);
            prepareMapCopy(state);
            markChanged(state);
            if (state.base_.has(key)) {
                state.assigned_.set(key, false);
            }
            else {
                state.assigned_.delete(key);
            }
            state.copy_.delete(key);
            return true;
        }
        clear() {
            const state = this[DRAFT_STATE];
            assertUnrevoked(state);
            if (latest(state).size) {
                prepareMapCopy(state);
                markChanged(state);
                state.assigned_ = new Map();
                each(state.base_, key => {
                    state.assigned_.set(key, false);
                });
                state.copy_.clear();
            }
        }
        forEach(cb, thisArg) {
            const state = this[DRAFT_STATE];
            assertUnrevoked(state);
            prepareMapCopy(state);
            latest(state).forEach((_value, key, _map) => {
                cb.call(thisArg, this.get(key), key, this);
            });
        }
        get(key) {
            const state = this[DRAFT_STATE];
            assertUnrevoked(state);
            const value = latest(state).get(key);
            if (state.finalized_ || !isDraftable(value)) {
                return value;
            }
            if (value !== state.base_.get(key)) {
                return value; // either already drafted or reassigned
            }
            // despite what it looks, this creates a draft only once, see above condition
            const draft = createProxy(state.scope_, value, state, key);
            prepareMapCopy(state);
            state.copy_.set(key, draft);
            return draft;
        }
        keys() {
            const state = this[DRAFT_STATE];
            assertUnrevoked(state);
            prepareMapCopy(state);
            return latest(state).keys();
        }
        values() {
            const iterator = this.keys();
            return iteratorFrom({
                next: () => {
                    const r = iterator.next();
                    /* istanbul ignore next */
                    if (r.done)
                        return r;
                    const value = this.get(r.value);
                    return {
                        done: false,
                        value
                    };
                }
            });
        }
        entries() {
            const iterator = this.keys();
            return iteratorFrom({
                next: () => {
                    const r = iterator.next();
                    /* istanbul ignore next */
                    if (r.done)
                        return r;
                    const value = this.get(r.value);
                    return {
                        done: false,
                        value: [r.value, value]
                    };
                }
            });
        }
        [Symbol.iterator]() {
            return this.entries();
        }
    }
    function iteratorFrom(iterable) {
        if (hasIteratorFrom) {
            return _globalIterator.from(iterable);
        }
        const iterator = {
            ...iterable,
            [Symbol.iterator]: () => iterator
        };
        return iterator;
    }
    function proxyMap_(target, parent) {
        // @ts-ignore
        const map = new DraftMap(target, parent);
        return [map, map[DRAFT_STATE]];
    }
    function prepareMapCopy(state) {
        if (!state.copy_) {
            state.assigned_ = new Map();
            state.copy_ = new Map(state.base_);
        }
    }
    class DraftSet extends Set {
        [DRAFT_STATE];
        constructor(target, parent) {
            super();
            this[DRAFT_STATE] = {
                type_: 3 /* ArchType.Set */,
                parent_: parent,
                scope_: parent ? parent.scope_ : getCurrentScope(),
                modified_: false,
                finalized_: false,
                copy_: undefined,
                base_: target,
                draft_: this,
                drafts_: new Map(),
                revoked_: false,
                isManual_: false,
                assigned_: undefined,
                callbacks_: []
            };
        }
        get size() {
            const state = this[DRAFT_STATE];
            assertUnrevoked(state);
            return latest(state).size;
        }
        has(value) {
            const state = this[DRAFT_STATE];
            assertUnrevoked(state);
            // bit of trickery here, to be able to recognize both the value, and the draft of its value
            if (!state.copy_) {
                return state.base_.has(value);
            }
            if (state.copy_.has(value))
                return true;
            if (state.drafts_.has(value) && state.copy_.has(state.drafts_.get(value)))
                return true;
            return false;
        }
        add(value) {
            const state = this[DRAFT_STATE];
            assertUnrevoked(state);
            if (!this.has(value)) {
                prepareSetCopy(state);
                markChanged(state);
                state.copy_.add(value);
                handleCrossReference(state, value, value);
            }
            return this;
        }
        delete(value) {
            if (!this.has(value)) {
                return false;
            }
            const state = this[DRAFT_STATE];
            assertUnrevoked(state);
            prepareSetCopy(state);
            markChanged(state);
            return (state.copy_.delete(value) ||
                (state.drafts_.has(value)
                    ? state.copy_.delete(state.drafts_.get(value))
                    : /* istanbul ignore next */ false));
        }
        clear() {
            const state = this[DRAFT_STATE];
            assertUnrevoked(state);
            if (latest(state).size) {
                prepareSetCopy(state);
                markChanged(state);
                state.copy_.clear();
            }
        }
        values() {
            const state = this[DRAFT_STATE];
            assertUnrevoked(state);
            prepareSetCopy(state);
            return state.copy_.values();
        }
        entries() {
            const state = this[DRAFT_STATE];
            assertUnrevoked(state);
            prepareSetCopy(state);
            return state.copy_.entries();
        }
        keys() {
            return this.values();
        }
        [Symbol.iterator]() {
            return this.values();
        }
        forEach(cb, thisArg) {
            const iterator = this.values();
            let result = iterator.next();
            while (!result.done) {
                cb.call(thisArg, result.value, result.value, this);
                result = iterator.next();
            }
        }
    }
    function proxySet_(target, parent) {
        // @ts-ignore
        const set = new DraftSet(target, parent);
        return [set, set[DRAFT_STATE]];
    }
    function prepareSetCopy(state) {
        if (!state.copy_) {
            // create drafts for all entries to preserve insertion order
            state.copy_ = new Set();
            state.base_.forEach(value => {
                if (isDraftable(value)) {
                    const draft = createProxy(state.scope_, value, state, value);
                    state.drafts_.set(value, draft);
                    state.copy_.add(draft);
                }
                else {
                    state.copy_.add(value);
                }
            });
        }
    }
    function assertUnrevoked(state /*ES5State | MapState | SetState*/) {
        if (state.revoked_)
            die(3, JSON.stringify(latest(state)));
    }
    function fixSetContents(target) {
        // For sets we clone before iterating, otherwise we can get in endless loop due to modifying during iteration, see #628
        // To preserve insertion order in all cases we then clear the set
        if (target.type_ === 3 /* ArchType.Set */ && target.copy_) {
            const copy = new Set(target.copy_);
            target.copy_.clear();
            copy.forEach(value => {
                target.copy_.add(getValue(value));
            });
        }
    }
    loadPlugin(PluginMapSet, { proxyMap_, proxySet_, fixSetContents });
}
