import { DRAFT_STATE, get, isObjectish, latest, loadPlugin, markChanged, PluginMove } from "../internal";
/**
 * Opt-in array segment move support for Immer's patch system.
 *
 * Enabling the plugin (`enableMovePatches()`) installs a `move` auxiliary API
 * on every draft proxy:
 *
 * ```ts
 * produceWithPatches(state, d => {
 *   d.move({
 *     fromPath: ["pages", 0, "blocks"], // path to the source array
 *     fromIndex: 2,                      // start index, pre-move coordinates
 *     count: 3,                          // number of elements
 *     toPath: ["pages", 1, "blocks"],   // path to the target array
 *     toIndex: 0                         // insertion index, pre-move coordinates
 *   })
 * })
 * ```
 *
 * The operation is recorded as a single `{op: "move"}` patch (never as
 * remove/add copies of the segment). The slot permutation is performed on the
 * draft copy with explicit slot snapshots so that sparse holes, explicit
 * `undefined` and duplicate object references all survive the move and the
 * forward/inverse patch round-trip.
 */
const MOVE_API_NAMES = new Set(["move", "moveSegment", "moveArray", "$move"]);
const hasOwn = Object.prototype.hasOwnProperty;
const HOLE_SLOT = { has: false, value: undefined };
function snapshotSlot(arr, index) {
    return hasOwn.call(arr, index)
        ? { has: true, value: arr[index] }
        : HOLE_SLOT;
}
function writeSlot(arr, index, slot) {
    if (slot.has) {
        arr[index] = slot.value;
    }
    else {
        // Remove the own property so the slot is a genuine hole again.
        delete arr[index];
    }
}
function toIntegerIndex(value, name) {
    const n = typeof value === "number" ? value : Number(value);
    if (!Number.isInteger(n)) {
        throw new Error(`[Immer] Invalid array move: ${name} must be an integer (got ${String(value)})`);
    }
    return n;
}
function normalizePath(path) {
    if (path == null)
        return [];
    if (Array.isArray(path)) {
        return path.map(segment => typeof segment === "string" && /^\d+$/.test(segment) ? Number(segment) : segment);
    }
    if (typeof path === "string") {
        if (path === "")
            return [];
        return path
            .split(".")
            .filter(segment => segment !== "")
            .map(segment => (/^\d+$/.test(segment) ? Number(segment) : segment));
    }
    throw new Error("[Immer] Invalid array move: path must be an array of keys or a dot-separated string");
}
function pickOption(spec, keys) {
    for (const key of keys) {
        if (spec[key] !== undefined)
            return spec[key];
    }
    return undefined;
}
/**
 * Accepts both the options-object form and the positional form
 * `(fromPath, fromIndex, count, toPath, toIndex)`.
 */
function parseMoveArgs(args) {
    let fromPath;
    let fromIndex;
    let count;
    let toPath;
    let toIndex;
    if (args.length === 1 && args[0] !== null && typeof args[0] === "object" && !Array.isArray(args[0])) {
        const spec = args[0];
        fromPath = pickOption(spec, ["fromPath", "sourcePath", "from", "source"]);
        fromIndex = pickOption(spec, ["fromIndex", "startIndex", "start", "sourceIndex"]);
        count = pickOption(spec, ["count", "length", "amount", "size"]);
        toPath = pickOption(spec, ["toPath", "targetPath", "to", "target"]);
        toIndex = pickOption(spec, ["toIndex", "targetIndex", "insertIndex", "targetInsertIndex", "at"]);
    }
    else if (args.length === 1 && Array.isArray(args[0]) && args[0].length === 5) {
        // Tuple form: move([fromPath, fromIndex, count, toPath, toIndex])
        ;
        [fromPath, fromIndex, count, toPath, toIndex] = args[0];
    }
    else {
        ;
        [fromPath, fromIndex, count, toPath, toIndex] = args;
    }
    if (fromPath === undefined || toPath === undefined) {
        throw new Error("[Immer] Invalid array move: expected {fromPath, fromIndex, count, toPath, toIndex} " +
            "or positional arguments (fromPath, fromIndex, count, toPath, toIndex)");
    }
    return {
        fromPath: normalizePath(fromPath),
        fromIndex: toIntegerIndex(fromIndex, "fromIndex"),
        count: count === undefined ? 1 : toIntegerIndex(count, "count"),
        toPath: normalizePath(toPath),
        toIndex: toIntegerIndex(toIndex, "toIndex")
    };
}
/**
 * Resolves a root-relative path to the draft array state at its end.
 * Path segments are read through the draft proxies so nested drafts are
 * created and tracked exactly like ordinary property access.
 */
function resolveArrayState(rootDraft, path) {
    let current = rootDraft;
    for (const key of path) {
        if (key === "__proto__" || key === "constructor" || key === "prototype") {
            throw new Error("[Immer] Patching reserved attributes like __proto__, prototype and constructor is not allowed");
        }
        current = get(current, key);
        if (current === null || !isObjectish(current)) {
            throw new Error(`[Immer] Cannot resolve move path: ${path.join("/") || "<root>"}`);
        }
    }
    const state = current?.[DRAFT_STATE];
    if (!state || state.type_ !== 1 /* ArchType.Array */) {
        throw new Error(`[Immer] Move path does not point to an array: ${path.join("/") || "<root>"}`);
    }
    return state;
}
/**
 * Returns the array's writable copy, creating a hole-preserving shallow copy
 * when needed. `prepareCopy`/`shallowCopy` may spread frozen arrays (which
 * turns holes into `undefined`); `slice` preserves holes, which the move
 * semantics must keep distinguishable.
 */
function ensureArrayCopy(state) {
    if (!state.copy_) {
        state.assigned_ ??= new Map();
        state.copy_ = Array.prototype.slice.call(state.base_);
    }
    return state.copy_;
}
function validateSourceRange(length, start, count) {
    if (start < 0)
        throw new Error(`[Immer] Invalid array move: fromIndex ${start} is negative`);
    if (count < 0)
        throw new Error(`[Immer] Invalid array move: count ${count} is negative`);
    if (start + count > length) {
        throw new Error(`[Immer] Invalid array move: source range [${start}, ${start + count}) is outside array length ${length}`);
    }
}
function validateTargetIndex(length, index) {
    if (index < 0)
        throw new Error(`[Immer] Invalid array move: toIndex ${index} is negative`);
    if (index > length) {
        throw new Error(`[Immer] Invalid array move: target insertion index ${index} is outside array length ${length}`);
    }
}
/**
 * Relocates a segment within one array using a full slot permutation.
 * Every slot (including holes) is snapshotted first, so the rewrite preserves
 * hole-ness, explicit `undefined` and shared references exactly.
 *
 * @returns the final start index of the moved segment and the insertion index
 *          (in post-move coordinates) that an inverse move must target.
 */
function moveWithinArray(arr, start, count, target) {
    const length = arr.length;
    validateSourceRange(length, start, count);
    validateTargetIndex(length, target);
    if (count === 0) {
        return { finalStart: start, inverseTarget: start };
    }
    // Target insertion point inside (or at either edge of) the moved range
    // leaves the array unchanged.
    if (start <= target && target <= start + count) {
        return { finalStart: start, inverseTarget: start };
    }
    const slots = new Array(length);
    for (let i = 0; i < length; i++)
        slots[i] = snapshotSlot(arr, i);
    const order = [];
    if (target < start) {
        // Move left: P=[0,target), M=[start,start+count), G=[target,start), T=rest
        for (let i = 0; i < target; i++)
            order.push(i);
        for (let i = start; i < start + count; i++)
            order.push(i);
        for (let i = target; i < start; i++)
            order.push(i);
        for (let i = start + count; i < length; i++)
            order.push(i);
    }
    else {
        // Move right (target > start + count):
        // P=[0,start), G=[start+count,target), M=[start,start+count), T=rest
        for (let i = 0; i < start; i++)
            order.push(i);
        for (let i = start + count; i < target; i++)
            order.push(i);
        for (let i = start; i < start + count; i++)
            order.push(i);
        for (let i = target; i < length; i++)
            order.push(i);
    }
    for (let i = 0; i < length; i++) {
        writeSlot(arr, i, slots[order[i]]);
    }
    if (target < start) {
        return { finalStart: target, inverseTarget: start + count };
    }
    return { finalStart: target - count, inverseTarget: start };
}
/**
 * Moves a segment from `src` to `dst` (distinct arrays). Source slots are
 * compacted out (preserving holes) and the segment slots are inserted at
 * `target`.
 */
function moveBetweenArrays(src, start, count, dst, target) {
    validateSourceRange(src.length, start, count);
    validateTargetIndex(dst.length, target);
    if (count === 0)
        return;
    const srcSlots = new Array(src.length);
    for (let i = 0; i < src.length; i++)
        srcSlots[i] = snapshotSlot(src, i);
    const dstSlots = new Array(dst.length);
    for (let i = 0; i < dst.length; i++)
        dstSlots[i] = snapshotSlot(dst, i);
    const segment = srcSlots.slice(start, start + count);
    // Compact the source: [0,start) followed by [start+count,length).
    const srcOrder = [];
    for (let i = 0; i < start; i++)
        srcOrder.push(i);
    for (let i = start + count; i < srcSlots.length; i++)
        srcOrder.push(i);
    for (let i = 0; i < srcOrder.length; i++) {
        writeSlot(src, i, srcSlots[srcOrder[i]]);
    }
    src.length = srcOrder.length;
    // Insert the segment into the target: [0,target) + segment + [target,length).
    dst.length = dstSlots.length + count;
    const dstOrder = [
        ...dstSlots.slice(0, target),
        ...segment,
        ...dstSlots.slice(target)
    ];
    for (let i = 0; i < dstOrder.length; i++) {
        writeSlot(dst, i, dstOrder[i]);
    }
}
let moveRecordId = 0;
function executeMove(state, args) {
    const scope = state.scope_;
    const rootState = scope.drafts_[0];
    if (!rootState || !rootState.draft_) {
        throw new Error("[Immer] Array move API can only be used inside a produce draft");
    }
    const rootDraft = rootState.draft_;
    const spec = parseMoveArgs(args);
    const srcState = resolveArrayState(rootDraft, spec.fromPath);
    const dstState = resolveArrayState(rootDraft, spec.toPath);
    // Validate every coordinate against the arrays as they exist before this
    // move, before allocating copies or touching any slot.
    const sameArray = srcState === dstState;
    const sourceLength = latest(srcState).length;
    const targetLength = sameArray ? sourceLength : latest(dstState).length;
    validateSourceRange(sourceLength, spec.fromIndex, spec.count);
    validateTargetIndex(targetLength, spec.toIndex);
    // No-op: zero-length segment or a same-array target inside the moved range.
    // Return before preparing a copy so structural sharing is preserved.
    const isNoop = spec.count === 0 ||
        (sameArray &&
            spec.toIndex >= spec.fromIndex &&
            spec.toIndex <= spec.fromIndex + spec.count);
    if (isNoop) {
        return rootDraft;
    }
    const sourceArr = ensureArrayCopy(srcState);
    const targetArr = sameArray ? sourceArr : ensureArrayCopy(dstState);
    let inverseFromIndex;
    let inverseToIndex;
    if (sameArray) {
        const result = moveWithinArray(sourceArr, spec.fromIndex, spec.count, spec.toIndex);
        inverseFromIndex = result.finalStart;
        inverseToIndex = result.inverseTarget;
    }
    else {
        moveBetweenArrays(sourceArr, spec.fromIndex, spec.count, targetArr, spec.toIndex);
        // In the post-forward target the segment starts exactly at toIndex;
        // in the compacted source the original start index is still valid.
        inverseFromIndex = spec.toIndex;
        inverseToIndex = spec.fromIndex;
    }
    markChanged(srcState);
    if (!sameArray)
        markChanged(dstState);
    srcState.moveRelocated_ = true;
    dstState.moveRelocated_ = true;
    const forward = {
        op: "move",
        from: [...spec.fromPath, spec.fromIndex],
        path: [...spec.toPath, spec.toIndex],
        count: spec.count
    };
    const inverse = sameArray
        ? {
            op: "move",
            from: [...spec.fromPath, inverseFromIndex],
            path: [...spec.toPath, inverseToIndex],
            count: spec.count
        }
        : {
            op: "move",
            from: [...spec.toPath, inverseFromIndex],
            path: [...spec.fromPath, inverseToIndex],
            count: spec.count
        };
    const record = {
        id: ++moveRecordId,
        fromPath: spec.fromPath,
        toPath: spec.toPath,
        fromIndex: spec.fromIndex,
        count: spec.count,
        toIndex: spec.toIndex,
        forward,
        inverse,
        srcState,
        dstState
    };
    scope.moveRecords_.push(record);
    (srcState.moveOps_ ??= []).push(record);
    if (!sameArray)
        (dstState.moveOps_ ??= []).push(record);
    return rootDraft;
}
/**
 * Applies a single `move` patch produced by the move API. The patch uses the
 * same pre-move coordinate convention as the API, so the shared engine
 * performs the same normalization (rightward same-array adjustment and
 * in-range no-op handling). Validation completes before any slot is written.
 */
function applyMovePatch(rootDraft, patch) {
    const movePatch = patch;
    const fromFull = movePatch.from;
    const targetFull = patch.path;
    if (!Array.isArray(fromFull) || fromFull.length < 1) {
        throw new Error("[Immer] Invalid move patch: missing 'from' path");
    }
    if (!Array.isArray(targetFull) || targetFull.length < 1) {
        throw new Error("[Immer] Invalid move patch: missing 'path' target");
    }
    const start = toIntegerIndex(fromFull[fromFull.length - 1], "from index");
    const target = toIntegerIndex(targetFull[targetFull.length - 1], "to index");
    const count = movePatch.count === undefined ? 1 : toIntegerIndex(movePatch.count, "count");
    const srcState = resolveArrayState(rootDraft, fromFull.slice(0, -1));
    const dstState = resolveArrayState(rootDraft, targetFull.slice(0, -1));
    const sameArray = srcState === dstState;
    const sourceArr = ensureArrayCopy(srcState);
    const targetArr = sameArray ? sourceArr : ensureArrayCopy(dstState);
    // Validate the whole plan before mutating either array.
    validateSourceRange(sourceArr.length, start, count);
    validateTargetIndex(targetArr.length, target);
    if (sameArray) {
        moveWithinArray(sourceArr, start, count, target);
    }
    else {
        moveBetweenArrays(sourceArr, start, count, targetArr, target);
    }
    markChanged(srcState);
    if (!sameArray)
        markChanged(dstState);
    // Subsequent nested patches in the same batch walk the relocated slots
    // through the proxy get trap; this flag makes those relocated base refs
    // get drafted at their final indices instead of leaking raw references.
    srcState.moveRelocated_ = true;
    dstState.moveRelocated_ = true;
}
/**
 * Enables the opt-in array `move` operation: installs the `move` draft
 * auxiliary API and teaches the patch application path about `move` patches.
 * Patch generation integration lives in the Patches plugin and picks up the
 * records stored on the scope/array states.
 */
export function enableMovePatches() {
    loadPlugin(PluginMove, {
        isMoveApi(prop) {
            return typeof prop === "string" && MOVE_API_NAMES.has(prop);
        },
        createMoveInterceptor(state) {
            return function moveInterceptor(...args) {
                return executeMove(state, args);
            };
        },
        applyMovePatch(rootDraft, patch) {
            applyMovePatch(rootDraft, patch);
        },
        hasMoveOps(state) {
            return state.moveOps_?.length > 0;
        }
    });
}
