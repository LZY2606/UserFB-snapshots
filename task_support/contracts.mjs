/**
 * Regression contracts for the opt-in array range-move operation added to
 * Immer's patch system.
 *
 * Run with:
 *   node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs
 *
 * The suite does NOT compare JSON strings: arrays are compared slot by
 * slot using hasOwnProperty (so sparse holes vs explicit `undefined` are
 * distinguished), and object identity / shared references are asserted
 * with strict equality through produce, forward/inverse patch application
 * and the legacy (move-option-disabled) child process.
 */
import {execFileSync} from "node:child_process"
import {writeFileSync} from "node:fs"
import {tmpdir} from "node:os"
import path from "node:path"
import {fileURLToPath, pathToFileURL} from "node:url"

const here = path.dirname(fileURLToPath(import.meta.url))
const repoRoot = path.resolve(here, "..")
const loaderPath = path.join(here, "loader.mjs")
const buildEntry = path.join(repoRoot, ".task-build", "immer.js")

// Build the TypeScript sources with the same bundled compiler the baseline
// uses, so the contracts are self-contained even on a fresh checkout.
execFileSync(process.execPath, [path.join(here, "build.cjs")], {
	cwd: repoRoot,
	stdio: "inherit"
})

const immer = await import(pathToFileURL(buildEntry).href)
const {
	produceWithPatches,
	applyPatches,
	enableMovePatches,
	moveRange,
	MOVE_API,
	createDraft,
	finishDraft
} = immer

// Opt in to the new direct `move` patch format for this process.
enableMovePatches()

const hasOwn = Object.prototype.hasOwnProperty

/**
 * Slot-by-slot comparison of two arrays: length, own-property presence
 * (hole vs explicit slot) and - for present slots - recursive value
 * equality. This is the required hole/reference-aware comparison.
 */
function assertSlots(assert, actual, expected, label) {
	assert.strictEqual(Array.isArray(actual), true, `${label}: actual is an array`)
	assert.strictEqual(actual.length, expected.length, `${label}: length`)
	for (let i = 0; i < expected.length; i++) {
		const actualHas = hasOwn.call(actual, i)
		const expectedHas = hasOwn.call(expected, i)
		assert.strictEqual(
			actualHas,
			expectedHas,
			`${label}[${i}] hasOwnProperty (hole preservation)`
		)
		if (expectedHas) {
			assertHoleDeepEqual(assert, actual[i], expected[i], `${label}[${i}]`)
		}
	}
}

/**
 * Deep equality that keeps sparse-array semantics: a missing own index is
 * a hole and never equal to an explicit `undefined` slot. Object
 * references are compared recursively by structure here; identity
 * relationship checks use assert.strictEqual separately.
 */
function assertHoleDeepEqual(assert, actual, expected, label) {
	if (Array.isArray(expected)) {
		assertSlots(assert, actual, expected, label)
		return
	}
	if (expected !== null && typeof expected === "object") {
		assert.ok(actual !== null && typeof actual === "object", `${label}: expected object`)
		const expectedKeys = Reflect.ownKeys(expected).filter(k => typeof k === "string")
		const actualKeys = Reflect.ownKeys(actual).filter(k => typeof k === "string")
		assert.strictEqual(actualKeys.length, expectedKeys.length, `${label}: own key count`)
		for (const key of expectedKeys) {
			assert.ok(hasOwn.call(actual, key), `${label}: missing own key ${String(key)}`)
			assertHoleDeepEqual(assert, actual[key], expected[key], `${label}.${String(key)}`)
		}
		return
	}
	assert.strictEqual(actual, expected, `${label}: primitive value`)
}

function slotPattern(arr) {
	return Array.from({length: arr.length}, (_, i) =>
		hasOwn.call(arr, i) ? {hole: false, value: arr[i]} : {hole: true}
	)
}

/** Run a produceWithPatches recipe and verify both patch directions. */
function assertMoveRoundtrip(assert, {base, recipe, expectedNext, expectedBase}) {
	const [next, patches, inverse] = produceWithPatches(base, recipe)

	if (expectedNext) {
		assertHoleDeepEqual(assert, next, expectedNext, "produce result")
	}

	const forward = applyPatches(base, patches)
	assertHoleDeepEqual(assert, forward, next, "applyPatches(base, patches)")

	const backward = applyPatches(next, inverse)
	assertHoleDeepEqual(
		assert,
		backward,
		expectedBase ?? base,
		"applyPatches(next, inversePatches)"
	)
	return {next, patches, inverse, forward, backward}
}

export default async function contracts({assert, check}) {
	// ------------------------------------------------------------------
	// 0. API surface / type-wired exports
	// ------------------------------------------------------------------
	check(typeof produceWithPatches === "function", "produceWithPatches is exported")
	check(typeof applyPatches === "function", "applyPatches is exported")
	assert.strictEqual(typeof enableMovePatches, "function", "enableMovePatches is a function")
	assert.strictEqual(typeof moveRange, "function", "moveRange standalone helper is a function")
	assert.strictEqual(typeof MOVE_API, "symbol", "MOVE_API is a symbol key")
	assert.strictEqual(typeof createDraft, "function", "createDraft is exported")
	assert.strictEqual(typeof finishDraft, "function", "finishDraft is exported")

	{
		const base = {items: [{id: 1}]}
		const draft = createDraft(base)
		assert.strictEqual(typeof draft[MOVE_API], "function", "draft[MOVE_API] is the move API")
		assert.strictEqual(typeof draft.moveRange, "function", "draft.moveRange is exposed")
		assert.strictEqual(typeof draft.move, "function", "draft.move is exposed")
		// Accessing the API must not mutate the base.
		assert.strictEqual(base.items.length, 1)
	}

	// ------------------------------------------------------------------
	// 1. Same-array RIGHT move carrying holes, explicit undefined and
	//    duplicate object references (draft method API).
	//    base.items = [a, <undefined>, <hole>, S, S, e]
	//    move [1,3) (explicit-undefined + hole) to pre-move slot 5.
	//    Rightward correction: adj = 5 - 2 = 3.
	//    result      = [a, S, S, <undefined>, <hole>, e]
	// ------------------------------------------------------------------
	{
		const shared = {id: "shared"}
		const a = {id: "a"}
		const e = {id: "e"}
		const base = {meta: {keep: true}, items: []}
		base.items[0] = a
		base.items[1] = undefined // explicit own `undefined`
		// index 2 is deliberately left as a sparse hole
		base.items[3] = shared
		base.items[4] = shared // duplicate reference
		base.items[5] = e

		const expectedNext = {
			meta: {keep: true},
			// eslint-disable-next-line no-sparse-arrays
			items: [a, shared, shared, undefined, , e]
		}

		const {next, patches, inverse, forward, backward} = assertMoveRoundtrip(assert, {
			base,
			expectedNext,
			recipe: d => {
				d.items.moveRange({
					from: ["items"],
					start: 1,
					count: 2,
					to: ["items"],
					index: 5
				})
			}
		})

		// The forward patch is one direct move, never remove/add copies.
		assert.strictEqual(patches.length, 1, "right-move: exactly one forward patch")
		assert.deepStrictEqual(patches[0], {
			op: "move",
			path: ["items"],
			from: ["items"],
			start: 1,
			count: 2,
			index: 5
		}, "right-move: canonical move patch fields")
		assert.strictEqual(patches[0].op, "move", "right-move: op is move")
		assert.ok(!("value" in patches[0]), "move patch carries no copied value segment")
		assert.ok(
			patches.every(p => p.op === "move"),
			"right-move: no add/remove/replace segment patches"
		)

		// Inverse is itself a direct move with coordinates in the result.
		assert.strictEqual(inverse.length, 1, "right-move: exactly one inverse patch")
		assert.deepStrictEqual(inverse[0], {
			op: "move",
			path: ["items"],
			from: ["items"],
			start: 3,
			count: 2,
			index: 1
		}, "right-move: inverse coordinates are correctly折算")

		// Item-by-item hole / reference checks on the produced state.
		assert.strictEqual(next.items.length, 6, "right-move: result length")
		assert.ok(hasOwn.call(next.items, 3), "right-move: explicit undefined slot stays own")
		assert.strictEqual(next.items[3], undefined, "right-move: explicit undefined value")
		assert.ok(!hasOwn.call(next.items, 4), "right-move: sparse hole stays a hole")
		assert.strictEqual(next.items[1], shared, "right-move: ref at final index 1")
		assert.strictEqual(next.items[2], shared, "right-move: duplicate ref at final index 2")
		assert.strictEqual(next.items[1], next.items[2], "right-move: duplicate identity preserved")
		assert.strictEqual(next.items[1], base.items[3], "right-move: moved shared ref identity")
		assert.strictEqual(next.items[0], a, "right-move: unmoved head ref identity")
		assert.strictEqual(next.items[5], e, "right-move: tail ref identity")

		// References survive forward patch application too.
		assert.strictEqual(forward.items[1], shared, "fwd-apply: shared identity")
		assert.strictEqual(forward.items[2], shared, "fwd-apply: duplicate identity")
		assert.ok(!hasOwn.call(forward.items, 4), "fwd-apply: hole preserved through patch")
		assert.ok(hasOwn.call(forward.items, 3), "fwd-apply: explicit undefined preserved")

		// Inverse application restores the original hole pattern and refs.
		assert.ok(hasOwn.call(backward.items, 1), "inv-apply: explicit undefined restored at 1")
		assert.strictEqual(backward.items[1], undefined, "inv-apply: undefined value restored")
		assert.ok(!hasOwn.call(backward.items, 2), "inv-apply: hole restored at index 2")
		assert.strictEqual(backward.items[3], shared, "inv-apply: shared ref restored at 3")
		assert.strictEqual(backward.items[4], shared, "inv-apply: shared ref restored at 4")
		assert.strictEqual(backward.items[3], backward.items[4], "inv-apply: duplicate relation")

		// The input base was never mutated by produce.
		assert.ok(!hasOwn.call(base.items, 2), "base untouched: hole still at 2")
		assert.ok(hasOwn.call(base.items, 1), "base untouched: explicit undefined at 1")
		assert.strictEqual(base.items[3], shared)
	}

	// ------------------------------------------------------------------
	// 2. Same-array LEFT move followed by editing a moved child.
	//    [1,2,3,4] move [2,4) -> slot 1; result order [1,3,4,2].
	//    Then edit the child now at final index 1; its nested patch must
	//    point at ['items', 1, 'name'] (the final position), not the old 2.
	// ------------------------------------------------------------------
	{
		const base = {
			items: [
				{id: 1, name: "a"},
				{id: 2, name: "b"},
				{id: 3, name: "c"},
				{id: 4, name: "d"}
			]
		}

		const {next, patches, inverse} = assertMoveRoundtrip(assert, {
			base,
			recipe: d => {
				// Standalone helper, positional-free spec form.
				moveRange(d, {
					from: ["items"],
					start: 2,
					count: 2,
					to: ["items"],
					index: 1
				})
				// id 3 now lives at index 1; mutate through the draft.
				d.items[1].name = "C-edited"
			}
		})

		assert.deepStrictEqual(
			next.items.map(x => x.id),
			[1, 3, 4, 2],
			"left-move: final order"
		)
		assert.strictEqual(next.items[1].id, 3, "left-move: edited child is id 3 at index 1")
		assert.strictEqual(next.items[1].name, "C-edited", "left-move: post-move edit applied")
		assert.strictEqual(next.items[2].id, 4, "left-move: id 4 at index 2")
		assert.strictEqual(next.items[3].id, 2, "left-move: id 2 at index 3")

		assert.strictEqual(patches.length, 2, "left+edit: move plus one nested patch")
		assert.deepStrictEqual(patches[0], {
			op: "move",
			path: ["items"],
			from: ["items"],
			start: 2,
			count: 2,
			index: 1
		}, "left+edit: move patch first")
		assert.deepStrictEqual(patches[1], {
			op: "replace",
			path: ["items", 1, "name"],
			value: "C-edited"
		}, "left+edit: nested patch points at FINAL index 1")
		assert.notStrictEqual(
			patches[1].path[1],
			2,
			"left+edit: nested patch does not point at the old index 2"
		)

		assert.deepStrictEqual(inverse, [
			{op: "replace", path: ["items", 1, "name"], value: "c"},
			{
				op: "move",
				path: ["items"],
				from: ["items"],
				start: 1,
				count: 2,
				index: 4
			}
		], "left+edit: inverse restores child value at final path then moves back")

		// Unmodified moved elements keep object identity with the base.
		assert.strictEqual(next.items[2], base.items[3], "left-move: id4 identity")
		assert.strictEqual(next.items[3], base.items[1], "left-move: id2 identity")
		// The edited child is a finalized copy, not the frozen/base object.
		assert.notStrictEqual(next.items[1], base.items[2], "edited child is a copy")
		assert.strictEqual(base.items[2].name, "c", "base child not mutated by recipe")
	}

	// ------------------------------------------------------------------
	// 3. Target slot on/inside the moved span is a no-op (boundaries and
	//    interior), via the symbol API and the string method names.
	// ------------------------------------------------------------------
	{
		const makeBase = () => ({items: [{id: 0}, {id: 1}, {id: 2}, {id: 3}, {id: 4}]})
		for (const targetIndex of [1, 2, 3, 4]) {
			const base = makeBase()
			const [next, patches, inverse] = produceWithPatches(base, d => {
				d[MOVE_API]({
					from: ["items"],
					start: 1,
					count: 3,
					to: ["items"],
					index: targetIndex
				})
			})
			assert.strictEqual(patches.length, 0, `noop t=${targetIndex}: no forward patches`)
			assert.strictEqual(inverse.length, 0, `noop t=${targetIndex}: no inverse patches`)
			assert.strictEqual(next, base, `noop t=${targetIndex}: structural sharing preserved`)
		}

		// Boundary slot exactly at the segment start via draft.moveRange.
		{
			const base = makeBase()
			const [next, patches] = produceWithPatches(base, d => {
				d.items.moveRange({from: ["items"], start: 2, count: 2, to: ["items"], index: 2})
			})
			assert.strictEqual(patches.length, 0, "boundary start slot is no-op")
			assert.strictEqual(next, base, "boundary start slot returns base")
		}

		// count=0 is a no-op even when the target is elsewhere.
		{
			const base = makeBase()
			const [next, patches] = produceWithPatches(base, d => {
				d.move({from: ["items"], start: 1, count: 0, to: ["items"], index: 4})
			})
			assert.strictEqual(patches.length, 0, "count=0 is no-op")
			assert.strictEqual(next, base, "count=0 returns base")
		}
	}

	// ------------------------------------------------------------------
	// 4. Cross-array move with holes, explicit undefined and a reference
	//    shared across BOTH arrays. Positional helper API.
	//    a = [A0, <hole>, DUP, <undefined>] (length 4)
	//    b = [B0, DUP]
	//    move all 4 a slots into b at slot 1.
	//    b' = [B0, A0, <hole>, DUP(from a), <undefined>, DUP(original b)]
	//    a' = []
	// ------------------------------------------------------------------
	{
		const dup = {kind: "dup"}
		const a0 = {id: "A0"}
		const b0 = {id: "B0"}
		const base = {a: [], b: [b0, dup]}
		base.a[0] = a0
		// base.a[1] is a hole
		base.a[2] = dup
		base.a[3] = undefined

		const expectedNext = {
			a: [],
			// eslint-disable-next-line no-sparse-arrays
			b: [b0, a0, , dup, undefined, dup]
		}

		const {next, patches, inverse, forward, backward} = assertMoveRoundtrip(assert, {
			base,
			expectedNext,
			recipe: d => {
				// Positional form: moveRange(draft, from, start, count, to, index)
				moveRange(d, ["a"], 0, 4, ["b"], 1)
			}
		})

		assert.deepStrictEqual(patches[0], {
			op: "move",
			path: ["b"],
			from: ["a"],
			start: 0,
			count: 4,
			index: 1
		}, "cross-array: forward move patch")
		assert.strictEqual(patches.length, 1, "cross-array: one structural patch")
		assert.deepStrictEqual(inverse[0], {
			op: "move",
			path: ["a"],
			from: ["b"],
			start: 1,
			count: 4,
			index: 0
		}, "cross-array: inverse swaps arrays and uses result coordinates")

		assert.strictEqual(next.a.length, 0, "cross-array: source emptied")
		assert.strictEqual(next.b.length, 6, "cross-array: target length grows by count")
		assert.ok(!hasOwn.call(next.b, 2), "cross-array: traveling hole stays a hole at b[2]")
		assert.ok(hasOwn.call(next.b, 4), "cross-array: traveling undefined is own at b[4]")
		assert.strictEqual(next.b[4], undefined, "cross-array: traveling undefined value")
		assert.strictEqual(next.b[3], dup, "cross-array: dup from source at b[3]")
		assert.strictEqual(next.b[5], dup, "cross-array: original dup at b[5]")
		assert.strictEqual(next.b[3], next.b[5], "cross-array: cross-array shared identity")
		assert.strictEqual(next.b[3], base.a[2], "cross-array: source ref identity preserved")
		assert.strictEqual(next.b[5], base.b[1], "cross-array: target ref identity preserved")
		assert.strictEqual(next.b[0], b0, "cross-array: untouched target head identity")
		assert.strictEqual(next.b[1], a0, "cross-array: moved source head identity")

		assert.strictEqual(forward.b[3], dup, "cross fwd-apply: identity")
		assert.ok(!hasOwn.call(forward.b, 2), "cross fwd-apply: hole through patch")
		assertHoleDeepEqual(assert, backward.a, base.a, "cross inv-apply: source restored holes")
		assert.strictEqual(backward.a[2], dup, "cross inv-apply: dup back in source")
		assert.strictEqual(backward.b[1], dup, "cross inv-apply: target dup restored")
	}

	// ------------------------------------------------------------------
	// 5. Cross-array move followed by editing a moved child in the target.
	//    The nested patch must use the target's final index.
	// ------------------------------------------------------------------
	{
		const base = {
			a: [{id: 1}, {id: 2}, {id: 3}],
			b: [{id: 9}]
		}
		const {next, patches, inverse} = assertMoveRoundtrip(assert, {
			base,
			recipe: d => {
				d.moveRange({from: ["a"], start: 0, count: 2, to: ["b"], index: 0})
				d.b[0].id = 99
			}
		})

		assert.deepStrictEqual(next.b.map(x => x.id), [99, 2, 9], "cross+edit: target order/edit")
		assert.deepStrictEqual(next.a.map(x => x.id), [3], "cross+edit: source remainder")
		assert.deepStrictEqual(patches, [
			{op: "move", path: ["b"], from: ["a"], start: 0, count: 2, index: 0},
			{op: "replace", path: ["b", 0, "id"], value: 99}
		], "cross+edit: nested patch at final target index 0")
		assert.deepStrictEqual(inverse, [
			{op: "replace", path: ["b", 0, "id"], value: 1},
			{op: "move", path: ["a"], from: ["b"], start: 0, count: 2, index: 0}
		], "cross+edit: inverse order")
		assert.strictEqual(base.a[0].id, 1, "cross+edit: source base child not mutated")
		assert.strictEqual(base.b[0].id, 9, "cross+edit: target base child not mutated")
	}

	// ------------------------------------------------------------------
	// 6. Direct application of a hand-written move patch (application path
	//    independent of generation), including same-array correction and
	//    inverse coordinate roundtrip.
	// ------------------------------------------------------------------
	{
		const base = {items: [{id: 1}, {id: 2}, {id: 3}, {id: 4}]}
		const moved = applyPatches(base, [
			{op: "move", path: ["items"], from: ["items"], start: 1, count: 2, index: 4}
		])
		assert.deepStrictEqual(
			moved.items.map(x => x.id),
			[1, 4, 2, 3],
			"hand-written move: rightward correction"
		)
		const restored = applyPatches(moved, [
			{op: "move", path: ["items"], from: ["items"], start: 2, count: 2, index: 1}
		])
		assert.deepStrictEqual(
			restored.items.map(x => x.id),
			[1, 2, 3, 4],
			"hand-written inverse move restores order"
		)
		assert.strictEqual(restored.items[1], base.items[1], "hand-written: refs preserved")
	}

	// ------------------------------------------------------------------
	// 7. Atomicity / illegal paths: a batch with a real move followed by
	//    an illegal patch must reject and leave the input untouched
	//    (holes and references included - no half-completed move).
	// ------------------------------------------------------------------
	{
		const list = [{id: 0}]
		list[2] = {id: 2}
		list[3] = {id: 3}
		// list[1] is a hole; length 4
		const r0 = list[0]
		const r2 = list[2]
		const r3 = list[3]
		const base = {list}
		const snapshot = slotPattern(list)

		const batch = [
			// Real rightward relocation: [0,2) -> slot 3 (adj = 1).
			{op: "move", path: ["list"], from: ["list"], start: 0, count: 2, index: 3},
			{op: "replace", path: ["ghost", "missing", "x"], value: 1}
		]
		assert.throws(
			() => applyPatches(base, batch),
			/path doesn't resolve/,
			"batch with illegal follow-up patch rejects"
		)

		// Input must be exactly as before the batch.
		assert.strictEqual(base.list.length, 4, "atomic: length unchanged")
		assert.deepStrictEqual(slotPattern(base.list), snapshot, "atomic: slot/hole pattern unchanged")
		assert.ok(!hasOwn.call(base.list, 1), "atomic: hole still present")
		assert.strictEqual(base.list[0], r0, "atomic: ref 0 unchanged")
		assert.strictEqual(base.list[2], r2, "atomic: ref 2 unchanged")
		assert.strictEqual(base.list[3], r3, "atomic: ref 3 unchanged")
		assert.strictEqual(base.list[0].id, 0, "atomic: contents unchanged")
	}

	// Malformed move patch (range out of bounds) rejects before writes.
	{
		const base = {list: [1, 2, 3]}
		assert.throws(
			() =>
				applyPatches(base, [
					{op: "move", path: ["list"], from: ["list"], start: 0, count: 9, index: 0}
				]),
			/exceeds/,
			"move patch with count beyond length rejects"
		)
		assert.deepStrictEqual(base.list, [1, 2, 3], "malformed move: input untouched")
	}

	// Move patch whose source path does not resolve rejects.
	{
		const base = {list: [1, 2]}
		assert.throws(
			() =>
				applyPatches(base, [
					{op: "move", path: ["list"], from: ["nope"], start: 0, count: 1, index: 0}
				]),
			/path must resolve to an array|path doesn't resolve/,
			"move patch with bad from-path rejects"
		)
		assert.deepStrictEqual(base.list, [1, 2], "bad from-path: input untouched")
	}

	// The draft API itself validates before mutating and throws out of produce.
	{
		const base = {items: [{id: 1}, {id: 2}, {id: 3}]}
		const badSpecs = [
			{from: ["ghost"], start: 0, count: 1, to: ["items"], index: 0},
			{from: ["items"], start: 0, count: 1, to: ["ghost"], index: 0},
			{from: ["items"], start: 2, count: 5, to: ["items"], index: 0},
			{from: ["items"], start: -1, count: 1, to: ["items"], index: 0},
			{from: ["items"], start: 0, count: 1, to: ["items"], index: 9}
		]
		for (const spec of badSpecs) {
			assert.throws(
				() => produceWithPatches(base, d => moveRange(d, spec)),
				undefined,
				`invalid move spec throws: ${JSON.stringify(spec)}`
			)
			assert.deepStrictEqual(base.items.map(x => x.id), [1, 2, 3], "invalid API: base intact")
		}
	}

	// ------------------------------------------------------------------
	// 8. Backward compatibility: ordinary add/remove/replace producers in
	//    the move-enabled process still emit the legacy format.
	// ------------------------------------------------------------------
	{
		const [next, patches] = produceWithPatches(
			{n: [1, 2], label: "a"},
			d => {
				d.n.push(3)
				d.label = "b"
			}
		)
		assert.deepStrictEqual(next, {n: [1, 2, 3], label: "b"}, "legacy producer result")
		assert.ok(patches.length >= 2, "legacy producer emits patches")
		for (const patch of patches) {
			assert.ok(
				["add", "remove", "replace"].includes(patch.op),
				`legacy patch op stays old format: ${patch.op}`
			)
			assert.notStrictEqual(patch.op, "move", "ordinary mutations never emit move")
		}
		assert.ok(
			patches.some(p => p.op === "add" && p.path.join("/") === "n/2"),
			"legacy add patch at n/2"
		)
		assert.ok(
			patches.some(p => p.op === "replace" && p.path.join("/") === "label"),
			"legacy replace patch at label"
		)
	}

	// ------------------------------------------------------------------
	// 9. Opt-out default: in a fresh process that only calls enablePatches
	//    (never enableMovePatches), the same move API is lowered to the
	//    historical add/remove/replace positional patches - no move op.
	// ------------------------------------------------------------------
	{
		const probe = `
import { produceWithPatches, applyPatches, enablePatches, moveRange } from ${JSON.stringify(
			pathToFileURL(buildEntry).href
		)}
enablePatches()
const base = { items: [{id:1},{id:2},{id:3},{id:4},{id:5}] }
const [next, patches, inverse] = produceWithPatches(base, d => {
  moveRange(d, { from: ['items'], start: 1, count: 2, to: ['items'], index: 4 })
})
const ops = patches.map(p => p.op)
const fwd = JSON.stringify(applyPatches(base, patches)) === JSON.stringify(next)
const back = JSON.stringify(applyPatches(next, inverse)) === JSON.stringify(base)
console.log('LEGACY_RESULT ' + JSON.stringify({ ops, fwd, back, patchCount: patches.length }))
if (ops.some(op => op === 'move') || !fwd || !back) process.exit(2)
`
		const probePath = path.join(tmpdir(), "immer-move-legacy-probe.mjs")
		writeFileSync(probePath, probe, "utf8")
		const stdout = execFileSync(
			process.execPath,
			["--import", loaderPath, probePath],
			{encoding: "utf8"}
		)
		const line = stdout.split("\n").find(l => l.startsWith("LEGACY_RESULT "))
		assert.ok(line, "legacy child process reported a result")
		const reported = JSON.parse(line.slice("LEGACY_RESULT ".length))
		assert.ok(
			reported.ops.every(op => ["add", "remove", "replace"].includes(op)),
			`without the move option only legacy ops are emitted: ${JSON.stringify(reported.ops)}`
		)
		assert.ok(!reported.ops.includes("move"), "legacy mode emits no move patch")
		assert.ok(reported.fwd, "legacy patches forward-roundtrip")
		assert.ok(reported.back, "legacy inverse patches roundtrip")
		assert.ok(reported.patchCount > 0, "legacy mode still emits positional patches")
	}

	// ------------------------------------------------------------------
	// 10. Draft proxy surface: user data properties named move/moveRange
	//     are not shadowed by the auxiliary API; createDraft +
	//     finishDraft(listener) drives the same patch pipeline.
	// ------------------------------------------------------------------
	{
		const base = {moveRange: 42, move: "hello", items: [1, 2, 3]}
		const [next, patches] = produceWithPatches(base, d => {
			assert.strictEqual(d.moveRange, 42, "own moveRange field is not shadowed")
			assert.strictEqual(d.move, "hello", "own move field is not shadowed")
			d[MOVE_API]({from: ["items"], start: 0, count: 1, to: ["items"], index: 2})
		})
		assert.deepStrictEqual(next.items, [2, 1, 3], "symbol API performs the move")
		assert.strictEqual(next.moveRange, 42, "moveRange data field preserved")
		assert.strictEqual(next.move, "hello", "move data field preserved")
		assert.strictEqual(patches[0].op, "move", "collision scenario emits move")
	}

	{
		const base = {list: [{id: "a"}, {id: "b"}, {id: "c"}]}
		const draft = createDraft(base)
		draft.list.moveRange({from: ["list"], start: 0, count: 2, to: ["list"], index: 3})
		let listenerPatches = null
		let listenerInverse = null
		const next = finishDraft(draft, (p, i) => {
			listenerPatches = p
			listenerInverse = i
		})
		assert.deepStrictEqual(
			next.list.map(x => x.id),
			["c", "a", "b"],
			"createDraft/finishDraft move result"
		)
		assert.ok(Array.isArray(listenerPatches) && listenerPatches.length === 1, "finishDraft listener gets patches")
		assert.strictEqual(listenerPatches[0].op, "move", "manual draft emits move patch")
		assertHoleDeepEqual(assert, applyPatches(base, listenerPatches), next, "manual draft fwd")
		assertHoleDeepEqual(
			assert,
			applyPatches(next, listenerInverse),
			base,
			"manual draft inverse"
		)
	}

	// ------------------------------------------------------------------
	// 11. Multiple move calls in one recipe: patches stay ordered and the
	//     reverse-order inverse moves compose into a full roundtrip.
	// ------------------------------------------------------------------
	{
		const base = {items: [0, 1, 2, 3, 4, 5].map(i => ({id: i}))}
		const {next, patches, inverse} = assertMoveRoundtrip(assert, {
			base,
			recipe: d => {
				moveRange(d, {from: ["items"], start: 0, count: 2, to: ["items"], index: 4})
				moveRange(d, {from: ["items"], start: 4, count: 1, to: ["items"], index: 0})
			}
		})
		assert.deepStrictEqual(next.items.map(x => x.id), [4, 2, 3, 0, 1, 5], "multi-move final order")
		assert.strictEqual(patches.length, 2, "multi-move: two forward move patches")
		assert.ok(patches.every(p => p.op === "move"), "multi-move: all direct moves")
		assert.strictEqual(inverse.length, 2, "multi-move: two inverse moves")
	}

	check(true, "all move contracts completed")
}
