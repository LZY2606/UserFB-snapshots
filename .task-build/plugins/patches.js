import { immerable } from "../immer";
import { get, each, has, getArchtype, getPrototypeOf, isSet, isMap, loadPlugin, getPlugin, die, isDraft, isDraftable, NOTHING, errors, DRAFT_STATE, getProxyDraft, isObjectish, isFunction, CONSTRUCTOR, PluginPatches, isArray, PROTOTYPE, PluginMove, isPluginLoaded } from "../internal";
export function enablePatches() {
    const errorOffset = 16;
    if (process.env.NODE_ENV !== "production") {
        errors.push('Sets cannot have "replace" patches.', function (op) {
            return "Unsupported patch operation: " + op;
        }, function (path) {
            return "Cannot apply patch, path doesn't resolve: " + path;
        }, "Patching reserved attributes like __proto__, prototype and constructor is not allowed");
    }
    function getPath(state, path = []) {
        // Step 1: Check if state has a stored key
        if (state.key_ !== undefined) {
            // Step 2: Validate the key is still valid in parent
            const parentCopy = state.parent_.copy_ ?? state.parent_.base_;
            const proxyDraft = getProxyDraft(get(parentCopy, state.key_));
            const valueAtKey = get(parentCopy, state.key_);
            if (valueAtKey === undefined) {
                return null;
            }
            // Check if the value at the key is still related to this draft
            // It should be either the draft itself or the copy. The base means the
            // original value was written back, which discards this draft's changes
            if (valueAtKey !== state.draft_ && valueAtKey !== state.copy_) {
                return null; // Value was replaced with something else
            }
            if (proxyDraft != null && proxyDraft.base_ !== state.base_) {
                return null; // Different draft
            }
            // Step 3: Handle Set case specially
            const isSet = state.parent_.type_ === 3 /* ArchType.Set */;
            let key;
            if (isSet) {
                // For Sets, find the index in the drafts_ map
                const setParent = state.parent_;
                key = Array.from(setParent.drafts_.keys()).indexOf(state.key_);
            }
            else {
                key = state.key_;
            }
            // Step 4: Validate key still exists in parent
            if (!((isSet && parentCopy.size > key) || has(parentCopy, key))) {
                return null; // Key deleted
            }
            // Once an array's elements have been shifted or reordered, a child's index
            // no longer matches its position in the base. The array generates a patch
            // for every index that changed (carrying the finalized child), so a nested
            // patch at the child's new index is redundant and, for an index past the
            // base length, points at a path that does not exist yet when it is applied.
            if (state.parent_.type_ === 1 /* ArchType.Array */ &&
                state.parent_.allIndicesReassigned_) {
                return null;
            }
            // Step 5: Add key to path
            path.push(key);
        }
        // Step 6: Recurse to parent if exists
        if (state.parent_) {
            return getPath(state.parent_, path);
        }
        // Step 7: At root - reverse path and validate
        path.reverse();
        try {
            // Validate path can be resolved from ROOT
            resolvePath(state.copy_, path);
        }
        catch (e) {
            return null; // Path invalid
        }
        return path;
    }
    // NEW: Add resolvePath helper function
    function resolvePath(base, path) {
        let current = base;
        for (let i = 0; i < path.length - 1; i++) {
            const key = path[i];
            current = get(current, key);
            if (!isObjectish(current) || current === null) {
                throw new Error(`Cannot resolve path at '${path.join("/")}'`);
            }
        }
        return current;
    }
    const REPLACE = "replace";
    const ADD = "add";
    const REMOVE = "remove";
    const MOVE = "move";
    function generatePatches_(state, basePath, scope) {
        const processed = (state.scope_.processedForPatches_ ??= new Set());
        if (processed.has(state)) {
            return;
        }
        processed.add(state);
        const { patches_, inversePatches_ } = scope;
        switch (state.type_) {
            case 0 /* ArchType.Object */:
            case 2 /* ArchType.Map */:
                return generatePatchesFromAssigned(state, basePath, patches_, inversePatches_);
            case 1 /* ArchType.Array */:
                return generateArrayPatches(state, basePath, patches_, inversePatches_);
            case 3 /* ArchType.Set */:
                return generateSetPatches(state, basePath, patches_, inversePatches_);
        }
    }
    function generateArrayPatches(state, basePath, patches, inversePatches) {
        // Arrays touched by the opt-in move API encode the entire relocation
        // with a single explicit `move` patch (the forward/inverse records are
        // assembled into the scope patch lists afterwards). Positional
        // replace/add/remove diffs would duplicate the relocation, and the
        // base/copy inversion below assumes ordinary length changes. Nested
        // patches of moved children are generated independently at their final
        // paths and survive this early return.
        if (isPluginLoaded(PluginMove) &&
            getPlugin(PluginMove).hasMoveOps(state)) {
            return;
        }
        let { base_, assigned_ } = state;
        let copy_ = state.copy_;
        // Reduce complexity by ensuring `base` is never longer.
        if (copy_.length < base_.length) {
            // @ts-ignore
            ;
            [base_, copy_] = [copy_, base_];
            [patches, inversePatches] = [inversePatches, patches];
        }
        const allReassigned = state.allIndicesReassigned_ === true;
        // Process replaced indices.
        for (let i = 0; i < base_.length; i++) {
            const copiedItem = copy_[i];
            const baseItem = base_[i];
            const isAssigned = allReassigned || assigned_?.get(i.toString());
            if (isAssigned && copiedItem !== baseItem) {
                const childState = copiedItem?.[DRAFT_STATE];
                if (childState && childState.modified_) {
                    // Skip - let the child generate its own patches
                    continue;
                }
                const path = basePath.concat([i]);
                patches.push({
                    op: REPLACE,
                    path,
                    // Need to maybe clone it, as it can in fact be the original value
                    // due to the base/copy inversion at the start of this function
                    value: clonePatchValueIfNeeded(copiedItem)
                });
                inversePatches.push({
                    op: REPLACE,
                    path,
                    value: clonePatchValueIfNeeded(baseItem)
                });
            }
        }
        // Process added indices.
        for (let i = base_.length; i < copy_.length; i++) {
            const path = basePath.concat([i]);
            patches.push({
                op: ADD,
                path,
                // Need to maybe clone it, as it can in fact be the original value
                // due to the base/copy inversion at the start of this function
                value: clonePatchValueIfNeeded(copy_[i])
            });
        }
        for (let i = copy_.length - 1; base_.length <= i; --i) {
            const path = basePath.concat([i]);
            inversePatches.push({
                op: REMOVE,
                path
            });
        }
    }
    // This is used for both Map objects and normal objects.
    function generatePatchesFromAssigned(state, basePath, patches, inversePatches) {
        const { base_, copy_, type_ } = state;
        each(state.assigned_, (key, assignedValue) => {
            const origValue = get(base_, key, type_);
            const value = get(copy_, key, type_);
            const op = !assignedValue ? REMOVE : has(base_, key) ? REPLACE : ADD;
            if (origValue === value && op === REPLACE)
                return;
            const path = basePath.concat(key);
            patches.push(op === REMOVE
                ? { op, path }
                : { op, path, value: clonePatchValueIfNeeded(value) });
            inversePatches.push(op === ADD
                ? { op: REMOVE, path }
                : op === REMOVE
                    ? { op: ADD, path, value: clonePatchValueIfNeeded(origValue) }
                    : { op: REPLACE, path, value: clonePatchValueIfNeeded(origValue) });
        });
    }
    function generateSetPatches(state, basePath, patches, inversePatches) {
        let { base_, copy_ } = state;
        let i = 0;
        base_.forEach((value) => {
            if (!copy_.has(value)) {
                const path = basePath.concat([i]);
                patches.push({
                    op: REMOVE,
                    path,
                    value
                });
                inversePatches.unshift({
                    op: ADD,
                    path,
                    value
                });
            }
            i++;
        });
        i = 0;
        copy_.forEach((value) => {
            if (!base_.has(value)) {
                const path = basePath.concat([i]);
                patches.push({
                    op: ADD,
                    path,
                    value
                });
                inversePatches.unshift({
                    op: REMOVE,
                    path,
                    value
                });
            }
            i++;
        });
    }
    function generateReplacementPatches_(baseValue, replacement, scope) {
        const { patches_, inversePatches_ } = scope;
        patches_.push({
            op: REPLACE,
            path: [],
            value: replacement === NOTHING ? undefined : replacement
        });
        inversePatches_.push({
            op: REPLACE,
            path: [],
            value: baseValue
        });
    }
    /**
     * Orders the final patch lists after all per-state generation:
     *
     * - Forward `move` patches (in call order) go FIRST, so that nested
     *   patches emitted afterwards — whose paths already point at final
     *   positions — are applied to the relocated array.
     * - Move inverses (in reverse call order) go LAST, after the inverses of
     *   nested edits (which reference final positions), so applying the
     *   inverse batch undoes child edits before undoing the relocation.
     */
    function assemblePatches_(scope) {
        const records = scope.moveRecords_;
        if (!records || records.length === 0)
            return;
        const movePatches = records.map(record => record.forward);
        const moveInversePatches = records
            .slice()
            .reverse()
            .map(record => record.inverse);
        scope.patches_ = [...movePatches, ...(scope.patches_ ?? [])];
        scope.inversePatches_ = [
            ...(scope.inversePatches_ ?? []),
            ...moveInversePatches
        ];
    }
    function applyPatches_(draft, patches) {
        patches.forEach(patch => {
            const { path, op } = patch;
            let base = draft;
            for (let i = 0; i < path.length - 1; i++) {
                const parentType = getArchtype(base);
                let p = path[i];
                if (typeof p !== "string" &&
                    typeof p !== "number" &&
                    typeof p !== "symbol") {
                    p = "" + p;
                }
                // See #738, avoid prototype pollution
                if ((parentType === 0 /* ArchType.Object */ || parentType === 1 /* ArchType.Array */) &&
                    (p === "__proto__" || p === CONSTRUCTOR))
                    die(errorOffset + 3);
                if (isFunction(base) && p === PROTOTYPE)
                    die(errorOffset + 3);
                base = get(base, p);
                if (base === null || !isObjectish(base))
                    die(errorOffset + 2, path.join("/"));
            }
            const type = getArchtype(base);
            const value = deepClonePatchValue(patch.value); // used to clone patch to ensure original patch is not modified, see #411
            const key = path[path.length - 1];
            switch (op) {
                case REPLACE:
                    switch (type) {
                        case 2 /* ArchType.Map */:
                            return base.set(key, value);
                        /* istanbul ignore next */
                        case 3 /* ArchType.Set */:
                            die(errorOffset);
                        default:
                            // if value is an object, then it's assigned by reference
                            // in the following add or remove ops, the value field inside the patch will also be modifyed
                            // so we use value from the cloned patch
                            // @ts-ignore
                            return (base[key] = value);
                    }
                case ADD:
                    switch (type) {
                        case 1 /* ArchType.Array */:
                            return key === "-"
                                ? base.push(value)
                                : base.splice(key, 0, value);
                        case 2 /* ArchType.Map */:
                            return base.set(key, value);
                        case 3 /* ArchType.Set */:
                            return base.add(value);
                        default:
                            return (base[key] = value);
                    }
                case REMOVE:
                    switch (type) {
                        case 1 /* ArchType.Array */:
                            return base.splice(key, 1);
                        case 2 /* ArchType.Map */:
                            return base.delete(key);
                        case 3 /* ArchType.Set */:
                            return base.delete(patch.value);
                        default:
                            return delete base[key];
                    }
                case MOVE:
                    // Range/segment relocation with pre-move coordinates.
                    // The Move plugin owns validation and the hole-preserving
                    // permutation; it validates the whole plan before writing.
                    if (!isPluginLoaded(PluginMove))
                        die(errorOffset + 1, op);
                    getPlugin(PluginMove).applyMovePatch(draft, patch);
                    return draft;
                default:
                    die(errorOffset + 1, op);
            }
        });
        return draft;
    }
    function deepClonePatchValue(obj) {
        if (!isDraftable(obj))
            return obj;
        if (isArray(obj))
            return obj.map(deepClonePatchValue);
        if (isMap(obj))
            return new Map(Array.from(obj.entries()).map(([k, v]) => [k, deepClonePatchValue(v)]));
        if (isSet(obj))
            return new Set(Array.from(obj).map(deepClonePatchValue));
        const cloned = Object.create(getPrototypeOf(obj));
        for (const key in obj)
            cloned[key] = deepClonePatchValue(obj[key]);
        if (has(obj, immerable))
            cloned[immerable] = obj[immerable];
        return cloned;
    }
    function clonePatchValueIfNeeded(obj) {
        if (isDraft(obj)) {
            return deepClonePatchValue(obj);
        }
        else
            return obj;
    }
    loadPlugin(PluginPatches, {
        applyPatches_,
        generatePatches_,
        generateReplacementPatches_,
        getPath,
        assemblePatches_
    });
}
