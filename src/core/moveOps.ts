import {
	DRAFT_STATE,
	ArchType,
	get,
	latest,
	prepareCopy,
	markChanged,
	isDraft,
	handleCrossReference
} from "../internal"
import type {
	ImmerScope,
	ImmerState,
	Patch,
	PatchPath,
	ProxyArrayState,
	MoveDraftApi,
	MoveRangeSpec
} from "../internal"

/**
 * Core implementation of the opt-in array range-move operation.
 *
 * A move relocates a contiguous segment of array slots - preserving sparse
 * holes, explicit `undefined` slots and object identity / shared
 * references - either inside one array or between two arrays. The same
 * coordinate semantics are used by the draft auxiliary API and by the
 * `move` patch applier, so a generated patch applied to the original
 * state reproduces exactly what the recipe did.
 *
 * Coordinate convention (all indices are interpreted against the array as
 * it exists immediately *before* the move):
 *
 * - `start`/`count` identify the segment `[start, start + count)` in the
 *   source array.
 * - `index` is an insertion slot in the target array (`0..length`).
 * - For a same-array move, slots after the segment are expressed in
 *   pre-move coordinates and are offset by `count` after extraction
 *   ("折算"). A target slot in the inclusive span `[start, start+count]`
 *   is a no-op (the block is dropped onto itself / its own edge).
 * - For a cross-array move the two arrays are independent, so no offset
 *   is applied between them.
 */

export const MOVE_OP = "move"

const hasOwn = Object.prototype.hasOwnProperty

/** Runtime gate for generating explicit `move` patches. */
let movePatchesEnabled = false

export function setMovePatchesEnabled(enabled: boolean): void {
	movePatchesEnabled = enabled
}

export function isMovePatchesEnabled(): boolean {
	return movePatchesEnabled
}

/**
 * A recorded move performed through the draft auxiliary API. Kept on the
 * scope so patch generation can emit one direct `move` patch per call and
 * an inverse `move` patch with coordinates valid in the finalized state.
 */
export interface MoveRecord {
	fromPath: PatchPath
	toPath: PatchPath
	start: number
	count: number
	index: number
	sameArray: boolean
	/** Coordinates of the inverse move, interpreted against the post-move state. */
	inverse: {
		fromPath: PatchPath
		toPath: PatchPath
		start: number
		count: number
		index: number
	}
	sourceState: ProxyArrayState
	targetState: ProxyArrayState
}

interface NormalizedMoveSpec {
	from: PatchPath
	start: number
	count: number
	to: PatchPath
	index: number
}

interface Slot {
	has: boolean
	value: any
}

function moveError(message: string): Error {
	return new Error(`[Immer] ${message}`)
}

function isCanonicalArrayKey(key: PropertyKey): key is string {
	if (typeof key !== "string") return false
	const n = Number(key)
	return Number.isInteger(n) && n >= 0 && String(n) === key
}

function normalizePath(path: unknown, name: string): PatchPath {
	if (!Array.isArray(path)) {
		throw moveError(`move ${name} path must be an array of string/number segments`)
	}
	for (const segment of path) {
		if (
			typeof segment !== "string" &&
			typeof segment !== "number" &&
			typeof segment !== "symbol"
		) {
			throw moveError(`move ${name} path contains an invalid segment: ${String(segment)}`)
		}
	}
	return path.slice() as PatchPath
}

function nonNegInt(value: unknown, name: string): number {
	if (typeof value !== "number" || !Number.isInteger(value) || value < 0) {
		throw moveError(`move ${name} must be a non-negative integer, got ${String(value)}`)
	}
	return value
}

/**
 * Accepts the canonical spec, the descriptive alias keys used by some
 * callers, and positional arguments `(from, start, count, to, index)`.
 */
export function normalizeMoveArgs(
	specOrFrom: MoveRangeSpec | PatchPath | Record<string, any>,
	rest: any[]
): NormalizedMoveSpec {
	let input: Record<string, any>
	if (Array.isArray(specOrFrom)) {
		const [start, count, to, index] = rest
		input = {from: specOrFrom, start, count, to, index}
	} else if (specOrFrom && typeof specOrFrom === "object") {
		input = specOrFrom as Record<string, any>
	} else {
		throw moveError(
			"moveRange expects a spec {from, start, count, to, index} or positional arguments (from, start, count, to, index)"
		)
	}

	const from = input.from ?? input.fromPath ?? input.sourcePath ?? input.source
	const to =
		input.to ??
		input.path ??
		input.toPath ??
		input.targetPath ??
		input.target
	const start = input.start ?? input.startIndex ?? input.sourceStart
	const count = input.count ?? input.quantity ?? input.amount
	const index =
		input.index ?? input.targetIndex ?? input.toIndex ?? input.insertIndex ?? input.insertAt

	return {
		from: normalizePath(from, "source"),
		to: normalizePath(to, "target"),
		start: nonNegInt(start, "start"),
		count: nonNegInt(count, "count"),
		index: nonNegInt(index, "index")
	}
}

/** Coerce a `move` patch (canonical or aliased fields) into a normalized spec. */
function coerceMovePatch(patch: Patch): NormalizedMoveSpec {
	return normalizeMoveArgs(patch as any, [])
}

function resolveArrayState(root: any, path: PatchPath, what: string): ProxyArrayState {
	let current: any = root
	for (let i = 0; i < path.length; i++) {
		const key = path[i]
		if (current === null || (typeof current !== "object" && typeof current !== "function")) {
			throw moveError(`move ${what} path doesn't resolve at "${path.join("/")}"`)
		}
		current = get(current, key as any)
	}
	const state: ImmerState | undefined = current?.[DRAFT_STATE]
	if (!state || state.type_ !== ArchType.Array) {
		throw moveError(`move ${what} path must resolve to an array: "${path.join("/")}"`)
	}
	return state as ProxyArrayState
}

function readRangeSlots(arr: any[], start: number, count: number): Slot[] {
	const slots: Slot[] = new Array(count)
	for (let i = 0; i < count; i++) {
		const key = start + i
		slots[i] = {has: hasOwn.call(arr, key), value: arr[key]}
	}
	return slots
}

function readSlotsExcept(arr: any[], start: number, count: number): Slot[] {
	const slots: Slot[] = []
	for (let i = 0; i < arr.length; i++) {
		if (i >= start && i < start + count) continue
		slots.push({has: hasOwn.call(arr, i), value: arr[i]})
	}
	return slots
}

function readAllSlots(arr: any[]): Slot[] {
	const slots: Slot[] = new Array(arr.length)
	for (let i = 0; i < arr.length; i++) {
		slots[i] = {has: hasOwn.call(arr, i), value: arr[i]}
	}
	return slots
}

/**
 * Rewrites an array in place from a full slot list. Slots with `has:false`
 * become genuine holes (no own property), so sparse gaps are preserved
 * rather than coerced to `undefined`.
 */
function writeSlots(arr: any[], slots: Slot[]): void {
	for (const key of Reflect.ownKeys(arr)) {
		if (isCanonicalArrayKey(key)) delete arr[key]
	}
	arr.length = slots.length
	for (let i = 0; i < slots.length; i++) {
		if (slots[i].has) arr[i] = slots[i].value
	}
}

function insertSlots(remainder: Slot[], at: number, segment: Slot[]): Slot[] {
	const out: Slot[] = []
	for (let i = 0; i < remainder.length; i++) {
		if (i === at) out.push(...segment)
		out.push(remainder[i])
	}
	if (at >= remainder.length) out.push(...segment)
	return out
}

/**
 * The move rewrites `copy_` slots directly (bypassing the proxy set trap),
 * so draft proxies that already occupy moved slots would otherwise only be
 * finalized against their original parent/key. Register a cross-reference
 * cleanup at the slot's FINAL location; the shared callback queue runs it
 * during finalization and replaces the draft with its finalized value at
 * the new index (this is the same mechanism the array-methods plugin uses
 * for values inserted through direct `copy_` mutations).
 */
function registerMovedDraftRefs(state: ProxyArrayState, slots: Slot[]): void {
	for (let i = 0; i < slots.length; i++) {
		const slot = slots[i]
		if (slot.has && isDraft(slot.value)) {
			handleCrossReference(state, i, slot.value)
		}
	}
}

/**
 * Same-array coordinate plan. Returns `noop: true` when the target slot
 * is on/inside the moved span (or count is zero). Otherwise `adj` is the
 * insertion slot in the array with the segment extracted.
 */
function planSameArrayMove(
	start: number,
	count: number,
	index: number
): {noop: true} | {noop: false; adj: number} {
	if (count === 0) return {noop: true}
	// The inclusive span [start, start+count] covers the block's own front
	// and back slots; relocating the block to either edge is the identity.
	if (index >= start && index <= start + count) return {noop: true}
	const adj = index < start ? index : index - count
	return {noop: false, adj}
}

function markMoveState(state: ProxyArrayState): void {
	prepareCopy(state)
	state.moveRelocated_ = true
	// The seed's reorder-aware patch machinery keys off this flag for
	// relocation detection and legacy positional patch generation. In
	// move-patch mode `generateArrayPatches` suppresses the positional diff
	// and emits the direct move patch instead.
	state.allIndicesReassigned_ = true
	markChanged(state)
	state.assigned_ ??= new Map()
	// Ensure patch generation runs for this state even though the array
	// length is unchanged (same-array moves).
	state.assigned_.set("length", true)
}

/**
 * Populate the relocation reference sets used by the draft get trap.
 * After a cross-array move a value now sitting in one array may originate
 * from the other array's base; merging every involved array's base
 * references makes the trap draft such relocated objects at their new
 * positions instead of handing back a raw base object (which a later
 * mutation could write through).
 */
function mergeBaseRefs(states: ProxyArrayState[]): void {
	for (const state of states) {
		const refs = (state.baseRefs_ ??= new Set<any>())
		for (const other of states) {
			for (const value of other.base_) refs.add(value)
		}
	}
}

/**
 * Validate all coordinates against the current arrays BEFORE any write,
 * then perform the hole-preserving relocation. Returns the inverse-move
 * descriptor (coordinates valid in the resulting state).
 */
function executeMove(
	sourceState: ProxyArrayState,
	targetState: ProxyArrayState,
	spec: NormalizedMoveSpec
): {sameArray: boolean; inverse: MoveRecord["inverse"]; adj?: number} | null {
	const {start, count, index} = spec
	const sameArray = sourceState === targetState

	const sourceLength = latest(sourceState).length
	const targetLength = latest(targetState).length

	if (start + count > sourceLength) {
		throw moveError(
			`move source range [${start}, ${start + count}) exceeds source array length ${sourceLength}`
		)
	}
	if (index > (sameArray ? sourceLength : targetLength)) {
		throw moveError(
			`move target insertion index ${index} exceeds target array length ${
				sameArray ? sourceLength : targetLength
			}`
		)
	}
	if (count === 0) return null

	if (sameArray) {
		const plan = planSameArrayMove(start, count, index)
		if (plan.noop) return null

		markMoveState(sourceState)
		mergeBaseRefs([sourceState])
		const arr = sourceState.copy_!
		const segment = readRangeSlots(arr, start, count)
		const remainder = readSlotsExcept(arr, start, count)
		const finalSlots = insertSlots(remainder, plan.adj, segment)
		writeSlots(arr, finalSlots)
		registerMovedDraftRefs(sourceState, finalSlots)

		// Inverse coordinates in the post-move array:
		// - forward moved left  (index < start): block lands at `adj=index`;
		//   undo with start=adj and target slot `start+count`.
		// - forward moved right (index > start+count): block lands at
		//   `adj=index-count`; undo with start=adj and target slot `start`.
		const inverseStart = plan.adj
		const inverseIndex = index < start ? start + count : start
		return {
			sameArray: true,
			adj: plan.adj,
			inverse: {
				fromPath: spec.to.slice(),
				toPath: spec.from.slice(),
				start: inverseStart,
				count,
				index: inverseIndex
			}
		}
	}

	// Cross-array move: extract from the source (shrinks by `count`) and
	// insert the very same slots - holes included - into the target.
	markMoveState(sourceState)
	markMoveState(targetState)
	mergeBaseRefs([sourceState, targetState])
	const sourceArr = sourceState.copy_!
	const targetArr = targetState.copy_!

	const segment = readRangeSlots(sourceArr, start, count)
	const sourceRemainder = readSlotsExcept(sourceArr, start, count)
	writeSlots(sourceArr, sourceRemainder)
	registerMovedDraftRefs(sourceState, sourceRemainder)

	const targetSlots = readAllSlots(targetArr)
	const targetFinal = insertSlots(targetSlots, index, segment)
	writeSlots(targetArr, targetFinal)
	registerMovedDraftRefs(targetState, targetFinal)

	return {
		sameArray: false,
		inverse: {
			// In the result the segment sits at target slot `index`; moving
			// it back inserts at source-remainder slot `start`.
			fromPath: spec.to.slice(),
			toPath: spec.from.slice(),
			start: index,
			count,
			index: start
		}
	}
}

/**
 * Draft auxiliary API entry point. Resolves the paths against the root
 * draft of the scope, performs the move and records it for patch
 * generation. Returns the record, or `null` for a no-op move.
 */
export function performMoveApi(
	rootDraft: any,
	specOrFrom: MoveRangeSpec | PatchPath | Record<string, any>,
	rest: any[]
): MoveRecord | null {
	const spec = normalizeMoveArgs(specOrFrom, rest)
	const sourceState = resolveArrayState(rootDraft, spec.from, "source")
	const targetState = resolveArrayState(rootDraft, spec.to, "target")
	const result = executeMove(sourceState, targetState, spec)
	if (!result) return null

	const scope: ImmerScope = sourceState.scope_
	const record: MoveRecord = {
		fromPath: spec.from.slice(),
		toPath: spec.to.slice(),
		start: spec.start,
		count: spec.count,
		index: spec.index,
		sameArray: result.sameArray,
		inverse: result.inverse,
		sourceState,
		targetState
	}
	;(scope.moveRecords_ ??= []).push(record)
	return record
}

/** Factory for the API function exposed on draft proxies. */
export function createDraftMoveApi(state: ImmerState): MoveDraftApi {
	return function draftMoveApi(specOrFrom: any, ...rest: any[]) {
		const scope = state.scope_
		const rootDraft =
			scope.drafts_ && scope.drafts_.length > 0 ? scope.drafts_[0].draft_ : state.draft_
		performMoveApi(rootDraft, specOrFrom, rest)
	} as MoveDraftApi
}

/**
 * Standalone auxiliary API: `moveRange(draft, spec)` or
 * `moveRange(draft, from, start, count, to, index)`.
 */
export function moveRange(
	draft: any,
	specOrFrom: MoveRangeSpec | PatchPath | Record<string, any>,
	...rest: any[]
): void {
	const state: ImmerState | undefined = draft?.[DRAFT_STATE]
	if (!state) {
		throw moveError("moveRange expects an Immer draft as its first argument")
	}
	const rootDraft = state.scope_.drafts_?.[0]?.draft_ ?? draft
	performMoveApi(rootDraft, specOrFrom, rest)
}

/**
 * Apply a single `move` patch. All path/index validation happens before
 * any slot is rewritten, so an invalid move patch never performs a
 * partial relocation.
 */
export function applyMovePatch(root: any, patch: Patch): void {
	const spec = coerceMovePatch(patch)
	const sourceState = resolveArrayState(root, spec.from, "source")
	const targetState = resolveArrayState(root, spec.to, "target")
	executeMove(sourceState, targetState, spec)
}

/**
 * Post-generation assembly: turn the recorded draft moves into explicit
 * `move` patches at the front of the forward patch list (so nested child
 * patches - which carry final-position paths - apply afterwards) and
 * append the inverse moves at the end of the inverse list (so child
 * inverse patches restore values at their final positions first).
 */
export function assembleMovePatches(scope: ImmerScope): void {
	const records = scope.moveRecords_
	const {patches_, inversePatches_} = scope
	// Without the opt-in move option the recorded moves are lowered to the
	// historical positional add/remove/replace diff (see
	// generateArrayPatches), so no direct move patches are assembled.
	if (!isMovePatchesEnabled() || !records || records.length === 0 || !patches_ || !inversePatches_)
		return

	const forwardMoves: Patch[] = []
	const inverseMoves: Patch[] = []

	for (const record of records) {
		forwardMoves.push({
			op: MOVE_OP,
			path: record.toPath.slice(),
			from: record.fromPath.slice(),
			start: record.start,
			count: record.count,
			index: record.index
		})
	}
	// Undo recorded moves in reverse recipe order.
	for (let i = records.length - 1; i >= 0; i--) {
		const record = records[i]
		const inv = record.inverse
		inverseMoves.push({
			op: MOVE_OP,
			path: inv.toPath.slice(),
			from: inv.fromPath.slice(),
			start: inv.start,
			count: inv.count,
			index: inv.index
		})
	}

	scope.patches_ = [...forwardMoves, ...patches_]
	scope.inversePatches_ = [...inversePatches_, ...inverseMoves]
}
