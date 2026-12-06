import { has, is, isDraftable, shallowCopy, latest, getCurrentScope, getPrototypeOf, DRAFT_STATE, die, createProxy, handleCrossReference, WRITABLE, CONFIGURABLE, ENUMERABLE, VALUE, isArray, isArrayIndex, MOVE_API, MOVE_METHOD_NAMES, createDraftMoveApi } from "../internal";
/**
 * Returns a new draft of the `base` object.
 *
 * The second argument is the parent draft-state (used internally).
 */
export function createProxyProxy(base, parent) {
    const baseIsArray = isArray(base);
    const state = {
        type_: baseIsArray ? 1 /* ArchType.Array */ : 0 /* ArchType.Object */,
        // Track which produce call this is associated with.
        scope_: parent ? parent.scope_ : getCurrentScope(),
        // True for both shallow and deep changes.
        modified_: false,
        // Used during finalization.
        finalized_: false,
        // Track which properties have been assigned (true) or deleted (false).
        // actually instantiated in `prepareCopy()`
        assigned_: undefined,
        // The parent draft state.
        parent_: parent,
        // The base state.
        base_: base,
        // The base proxy.
        draft_: null, // set below
        // The base copy with any updated values.
        copy_: null,
        // Called by the `produce` function.
        revoke_: null,
        isManual_: false,
        // `callbacks` actually gets assigned in `createProxy`
        callbacks_: undefined
    };
    // the traps must target something, a bit like the 'real' base.
    // but also, we need to be able to determine from the target what the relevant state is
    // (to avoid creating traps per instance to capture the state in closure,
    // and to avoid creating weird hidden properties as well)
    // So the trick is to use 'state' as the actual 'target'! (and make sure we intercept everything)
    // Note that in the case of an array, we put the state in an array to have better Reflect defaults ootb
    let target = state;
    let traps = objectTraps;
    if (baseIsArray) {
        target = [state];
        traps = arrayTraps;
    }
    const { revoke, proxy } = Proxy.revocable(target, traps);
    state.draft_ = proxy;
    state.revoke_ = revoke;
    return [proxy, state];
}
const hasOwn = Object.prototype.hasOwnProperty;
/**
 * Object drafts
 */
export const objectTraps = {
    get(state, prop) {
        if (prop === DRAFT_STATE)
            return state;
        // Opt-in array range-move auxiliary API exposed on every draft.
        // The symbol key never collides with user data; the string method
        // names are only intercepted when the draft's own state does not
        // define a property with the same name.
        if (prop === MOVE_API) {
            return createDraftMoveApi(state);
        }
        if (typeof prop === "string" &&
            MOVE_METHOD_NAMES.includes(prop) &&
            !hasOwn.call(latest(state), prop)) {
            return createDraftMoveApi(state);
        }
        let arrayPlugin = state.scope_.arrayMethodsPlugin_;
        const isArrayWithStringProp = state.type_ === 1 /* ArchType.Array */ && typeof prop === "string";
        // Intercept array methods so that we can override
        // behavior and skip proxy creation for perf
        if (isArrayWithStringProp) {
            if (arrayPlugin?.isArrayOperationMethod(prop)) {
                return arrayPlugin.createMethodInterceptor(state, prop);
            }
        }
        const source = latest(state);
        if (!hasOwn.call(source, prop)) {
            // non-existing or non-own property...
            return readPropFromProto(state, source, prop);
        }
        const value = source[prop];
        if (state.finalized_ ||
            value === null ||
            (typeof value !== "object" && typeof value !== "function") ||
            !isDraftable(value)) {
            return value;
        }
        // During mutating array operations, defer proxy creation for array elements
        // This optimization avoids creating unnecessary proxies during sort/reverse
        if (isArrayWithStringProp &&
            state.operationMethod &&
            arrayPlugin?.isMutatingArrayMethod(state.operationMethod) &&
            isArrayIndex(prop)) {
            // Return raw value during mutating operations, create proxy only if modified
            return value;
        }
        // Check for existing draft in modified state.
        // Assigned values are never drafted. This catches any drafts we created, too.
        if (value === peek(state.base_, prop) ||
            isRelocatedBaseRef(state, prop, value)) {
            prepareCopy(state);
            // Ensure array keys are always numbers
            const childKey = state.type_ === 1 /* ArchType.Array */ ? +prop : prop;
            const childDraft = createProxy(state.scope_, value, state, childKey);
            return (state.copy_[childKey] = childDraft);
        }
        return value;
    },
    has(state, prop) {
        return prop in latest(state);
    },
    ownKeys(state) {
        return Reflect.ownKeys(latest(state));
    },
    set(state, prop /* strictly not, but helps TS */, value) {
        // An own property shadows any setter on the prototype chain
        const source = latest(state);
        const desc = hasOwn.call(source, prop)
            ? undefined
            : getDescriptorFromProto(source, prop);
        if (desc?.set) {
            // special case: if this write is captured by a setter, we have
            // to trigger it with the correct context
            desc.set.call(state.draft_, value);
            return true;
        }
        if (!state.modified_) {
            // the last check is because we need to be able to distinguish setting a non-existing to undefined (which is a change)
            // from setting an existing property with value undefined to undefined (which is not a change)
            const current = peek(latest(state), prop);
            // special case, if we assigning the original value to a draft, we can ignore the assignment
            const currentState = current?.[DRAFT_STATE];
            if (currentState && currentState.base_ === value) {
                state.copy_[prop] = value;
                // The property still holds its base value, so nothing was assigned
                // and nothing was deleted. `false` here reads as a deletion later.
                state.assigned_.delete(prop);
                return true;
            }
            if (is(value, current) &&
                (value !== undefined || has(state.base_, prop, state.type_)))
                return true;
            prepareCopy(state);
            markChanged(state);
        }
        if ((state.copy_[prop] === value &&
            // special case: handle new props with value 'undefined'
            (value !== undefined || has(state.copy_, prop, state.type_))) ||
            // special case: NaN
            (Number.isNaN(value) && Number.isNaN(state.copy_[prop])))
            return true;
        // @ts-ignore
        state.copy_[prop] = value;
        state.assigned_.set(prop, true);
        handleCrossReference(state, prop, value);
        return true;
    },
    deleteProperty(state, prop) {
        prepareCopy(state);
        // The `undefined` check is a fast path for pre-existing keys.
        if (peek(state.base_, prop) !== undefined || prop in state.base_) {
            state.assigned_.set(prop, false);
            markChanged(state);
        }
        else {
            // if an originally not assigned property was deleted
            state.assigned_.delete(prop);
        }
        if (state.copy_) {
            delete state.copy_[prop];
        }
        return true;
    },
    // Note: We never coerce `desc.value` into an Immer draft, because we can't make
    // the same guarantee in ES5 mode.
    getOwnPropertyDescriptor(state, prop) {
        const owner = latest(state);
        const desc = Reflect.getOwnPropertyDescriptor(owner, prop);
        if (!desc)
            return desc;
        return {
            [WRITABLE]: true,
            [CONFIGURABLE]: state.type_ !== 1 /* ArchType.Array */ || prop !== "length",
            [ENUMERABLE]: desc[ENUMERABLE],
            [VALUE]: owner[prop]
        };
    },
    defineProperty() {
        die(11);
    },
    getPrototypeOf(state) {
        return getPrototypeOf(state.base_);
    },
    setPrototypeOf() {
        die(12);
    }
};
/**
 * Array drafts
 */
const arrayTraps = {
    get(state, prop, receiver) {
        return objectTraps.get(state[0], prop, receiver);
    },
    has(state, prop) {
        return prop in latest(state[0]);
    },
    ownKeys(state) {
        return Reflect.ownKeys(latest(state[0]));
    },
    getOwnPropertyDescriptor(state, prop) {
        return objectTraps.getOwnPropertyDescriptor(state[0], prop);
    },
    defineProperty() {
        die(11);
    },
    getPrototypeOf(state) {
        return getPrototypeOf(state[0].base_);
    },
    setPrototypeOf() {
        die(12);
    }
};
arrayTraps.deleteProperty = function (state, prop) {
    if (process.env.NODE_ENV !== "production" && isNaN(parseInt(prop)))
        die(13);
    // @ts-ignore
    return arrayTraps.set.call(this, state, prop, undefined);
};
arrayTraps.set = function (state, prop, value) {
    if (process.env.NODE_ENV !== "production" &&
        prop !== "length" &&
        isNaN(parseInt(prop)))
        die(14);
    return objectTraps.set.call(this, state[0], prop, value, state[0]);
};
// Access a property without creating an Immer draft.
function peek(draft, prop) {
    const state = draft[DRAFT_STATE];
    const source = state ? latest(state) : draft;
    return source[prop];
}
// Reordering array methods (reverse, sort) from the array-methods plugin run
// natively on `copy_`, which still holds raw base references. This relocates an
// un-drafted base object to a position where it no longer matches `base_[prop]`,
// so the normal positional check above misses it and the get trap would hand back
// the raw base object, breaking the guarantee that the base state is never mutated.
// Detect such a relocated base reference so it is drafted before being exposed.
//
// Membership in `baseRefs_` is what identifies it, not `assigned_`: once elements
// have been reordered, `assigned_` is keyed by index and no longer describes the
// value that now sits there (e.g. a base object relocated onto an index that
// `push` or `unshift` assigned earlier). Objects the user newly assigned are
// never in `baseRefs_`, so they are still returned as-is.
function isRelocatedBaseRef(state, prop, value) {
    if (state.type_ !== 1 /* ArchType.Array */ ||
        !state.allIndicesReassigned_ ||
        !isDraftable(value) ||
        value[DRAFT_STATE]) {
        return false;
    }
    // Built on first use: most producers never read an element after a
    // reordering call, and building the set is O(n)
    const arrayState = state;
    return (arrayState.baseRefs_ ??= new Set(arrayState.base_)).has(value);
}
function readPropFromProto(state, source, prop) {
    const desc = getDescriptorFromProto(source, prop);
    return desc
        ? VALUE in desc
            ? desc[VALUE]
            : // This is a very special case, if the prop is a getter defined by the
                // prototype, we should invoke it with the draft as context!
                desc.get?.call(state.draft_)
        : undefined;
}
function getDescriptorFromProto(source, prop) {
    // 'in' checks proto!
    if (!(prop in source))
        return undefined;
    let proto = getPrototypeOf(source);
    while (proto) {
        const desc = Object.getOwnPropertyDescriptor(proto, prop);
        if (desc)
            return desc;
        proto = getPrototypeOf(proto);
    }
    return undefined;
}
export function markChanged(state) {
    if (!state.modified_) {
        state.modified_ = true;
        if (state.parent_) {
            markChanged(state.parent_);
        }
    }
}
export function prepareCopy(state) {
    if (!state.copy_) {
        // Actually create the `assigned_` map now that we
        // know this is a modified draft.
        state.assigned_ = new Map();
        state.copy_ = shallowCopy(state.base_, state.scope_.immer_.useStrictShallowCopy_);
    }
}
