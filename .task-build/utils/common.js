import { DRAFT_STATE, DRAFTABLE, die } from "../internal";
const O = Object;
export const getPrototypeOf = O.getPrototypeOf;
export const CONSTRUCTOR = "constructor";
export const PROTOTYPE = "prototype";
export const CONFIGURABLE = "configurable";
export const ENUMERABLE = "enumerable";
export const WRITABLE = "writable";
export const VALUE = "value";
/** Returns true if the given value is an Immer draft */
/*#__PURE__*/
export let isDraft = (value) => !!value && !!value[DRAFT_STATE];
/**
 * Returns true if the given value is an Immer draft that has been modified,
 * either directly or through one of its nested drafts. Modifications made to
 * a nested draft mark all of its parent drafts as modified as well, so this
 * also reports modifications that happened anywhere inside the given draft.
 * Returns false for values that are not drafts.
 */
/*#__PURE__*/
export function isModified(value) {
    if (!isDraft(value))
        return false;
    return value[DRAFT_STATE].modified_;
}
/** Returns true if the given value can be drafted by Immer */
/*#__PURE__*/
export function isDraftable(value) {
    if (!value || (typeof value !== "object" && typeof value !== "function"))
        return false;
    return (isPlainObject(value) ||
        isArray(value) ||
        !!value[DRAFTABLE] ||
        !!value[CONSTRUCTOR]?.[DRAFTABLE] ||
        isMap(value) ||
        isSet(value));
}
const objectCtorString = O[PROTOTYPE][CONSTRUCTOR].toString();
const cachedCtorStrings = new WeakMap();
/*#__PURE__*/
export function isPlainObject(value) {
    if (!value || !isObjectish(value))
        return false;
    const proto = getPrototypeOf(value);
    if (proto === null || proto === O[PROTOTYPE])
        return true;
    const Ctor = O.hasOwnProperty.call(proto, CONSTRUCTOR) && proto[CONSTRUCTOR];
    if (Ctor === Object)
        return true;
    if (!isFunction(Ctor))
        return false;
    let ctorString = cachedCtorStrings.get(Ctor);
    if (ctorString === undefined) {
        ctorString = Function.toString.call(Ctor);
        cachedCtorStrings.set(Ctor, ctorString);
    }
    return ctorString === objectCtorString;
}
export function original(value) {
    if (!isDraft(value))
        die(15, value);
    return value[DRAFT_STATE].base_;
}
export function each(obj, iter, strict = true) {
    const type = getArchtype(obj);
    if (type === 0 /* ArchType.Object */) {
        // If strict, we do a full iteration including symbols and non-enumerable properties
        // Otherwise, we only iterate enumerable string properties for performance
        const keys = strict ? Reflect.ownKeys(obj) : O.keys(obj);
        for (let i = 0; i < keys.length; i++) {
            const key = keys[i];
            iter(key, obj[key], obj);
        }
    }
    else if (type === 1 /* ArchType.Array */) {
        for (let i = 0; i < obj.length; i++)
            iter(i, obj[i], obj);
    }
    else {
        obj.forEach((entry, index) => iter(index, entry, obj));
    }
}
/*#__PURE__*/
export function getArchtype(thing) {
    const state = thing[DRAFT_STATE];
    return state
        ? state.type_
        : isArray(thing)
            ? 1 /* ArchType.Array */
            : isMap(thing)
                ? 2 /* ArchType.Map */
                : isSet(thing)
                    ? 3 /* ArchType.Set */
                    : 0 /* ArchType.Object */;
}
/*#__PURE__*/
export let has = (thing, prop, type = getArchtype(thing)) => type === 2 /* ArchType.Map */
    ? thing.has(prop)
    : O[PROTOTYPE].hasOwnProperty.call(thing, prop);
/*#__PURE__*/
export let get = (thing, prop, type = getArchtype(thing)) => 
// @ts-ignore
type === 2 /* ArchType.Map */ ? thing.get(prop) : thing[prop];
/*#__PURE__*/
export let set = (thing, propOrOldValue, value, type = getArchtype(thing)) => {
    if (type === 2 /* ArchType.Map */)
        thing.set(propOrOldValue, value);
    else if (type === 3 /* ArchType.Set */) {
        thing.add(value);
    }
    else
        thing[propOrOldValue] = value;
};
/*#__PURE__*/
export function is(x, y) {
    // From: https://github.com/facebook/fbjs/blob/c69904a511b900266935168223063dd8772dfc40/packages/fbjs/src/core/shallowEqual.js
    if (x === y) {
        return x !== 0 || 1 / x === 1 / y;
    }
    else {
        return x !== x && y !== y;
    }
}
export let isArray = Array.isArray;
/*#__PURE__*/
export let isMap = (target) => target instanceof Map;
/*#__PURE__*/
export let isSet = (target) => target instanceof Set;
export let isObjectish = (target) => typeof target === "object";
export let isFunction = (target) => typeof target === "function";
export let isBoolean = (target) => typeof target === "boolean";
export function isArrayIndex(value) {
    const n = +value;
    return Number.isInteger(n) && String(n) === value;
}
export let getProxyDraft = (value) => {
    if (!isObjectish(value))
        return null;
    return value?.[DRAFT_STATE];
};
/*#__PURE__*/
export let latest = (state) => state.copy_ || state.base_;
export let getValue = (value) => {
    const proxyDraft = getProxyDraft(value);
    // Use the copy only if the draft was actually modified. An unmodified
    // draft can still have a copy_ (e.g. the get trap caches child drafts
    // there), and using it would both break structural sharing and leak
    // soon-to-be-revoked child drafts into the result.
    return proxyDraft ? getFinalValue(proxyDraft) : value;
};
export let getFinalValue = (state) => state.modified_ ? state.copy_ : state.base_;
const arrayValues = Array[PROTOTYPE][Symbol.iterator];
/**
 * True when the array has at least one genuine sparse hole (an index with
 * no own property). Unlike `includes(undefined)`, this distinguishes holes
 * from explicitly assigned `undefined` slots.
 */
function arrayHasHoles(base) {
    for (let i = 0; i < base.length; i++) {
        if (!O.prototype.hasOwnProperty.call(base, i))
            return true;
    }
    return false;
}
/*#__PURE__*/
export function shallowCopy(base, strict) {
    if (isMap(base)) {
        return new Map(base);
    }
    if (isSet(base)) {
        return new Set(base);
    }
    if (isArray(base)) {
        // V8's `slice` is very slow on frozen arrays, while spread is not.
        // Spread goes through the iterator and turns sparse holes into
        // explicit `undefined`, so it may only be used for dense arrays.
        // `Array.prototype.slice` preserves holes (and explicit undefined).
        if (O.isFrozen(base) &&
            O.getPrototypeOf(base) === Array[PROTOTYPE] &&
            base[Symbol.iterator] === arrayValues &&
            !arrayHasHoles(base) &&
            (strict !== true || !base.includes(undefined))) {
            return [...base];
        }
        return Array[PROTOTYPE].slice.call(base);
    }
    const isPlain = isPlainObject(base);
    if (strict === true || (strict === "class_only" && !isPlain)) {
        // Perform a strict copy
        const descriptors = O.getOwnPropertyDescriptors(base);
        delete descriptors[DRAFT_STATE];
        let keys = Reflect.ownKeys(descriptors);
        for (let i = 0; i < keys.length; i++) {
            const key = keys[i];
            const desc = descriptors[key];
            if (desc[WRITABLE] === false) {
                desc[WRITABLE] = true;
                desc[CONFIGURABLE] = true;
            }
            // like object.assign, we will read any _own_, get/set accessors. This helps in dealing
            // with libraries that trap values, like mobx or vue
            // unlike object.assign, non-enumerables will be copied as well
            if (desc.get || desc.set)
                descriptors[key] = {
                    [CONFIGURABLE]: true,
                    [WRITABLE]: true, // could live with !!desc.set as well here...
                    [ENUMERABLE]: desc[ENUMERABLE],
                    [VALUE]: base[key]
                };
        }
        return O.create(getPrototypeOf(base), descriptors);
    }
    else {
        // perform a sloppy copy
        const proto = getPrototypeOf(base);
        if (proto !== null && isPlain) {
            return { ...base }; // assumption: better inner class optimization than the assign below
        }
        const obj = O.create(proto);
        return O.assign(obj, base);
    }
}
export function freeze(obj, deep = false) {
    if (isFrozen(obj) || isDraft(obj) || !isDraftable(obj))
        return obj;
    if (getArchtype(obj) > 1 /* Map or Set */) {
        O.defineProperties(obj, {
            set: dontMutateMethodOverride,
            add: dontMutateMethodOverride,
            clear: dontMutateMethodOverride,
            delete: dontMutateMethodOverride
        });
    }
    O.freeze(obj);
    // See #590, don't recurse into non-enumerable / Symbol properties when freezing
    if (deep)
        each(obj, freezeChild, false);
    return obj;
}
function freezeChild(_key, value) {
    if (value !== null &&
        (typeof value === "object" || typeof value === "function"))
        freeze(value, true);
}
function dontMutateFrozenCollections() {
    die(2);
}
const dontMutateMethodOverride = {
    [VALUE]: dontMutateFrozenCollections
};
export function isFrozen(obj) {
    // Fast path: primitives and null/undefined are always "frozen"
    if (obj === null || !isObjectish(obj))
        return true;
    return O.isFrozen(obj);
}
