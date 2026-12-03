// Contract suite for the opt-in Immer array `move` patch operation.
//
// The runner (task_support/run-contracts.mjs) invokes this default export with
// the counting node:assert/strict proxy `assert` and `check(condition, message)`.
// Every check below compares sparse-hole ownership and object identity slot by
// slot; JSON string comparison is never used as the sole oracle.

import { execFileSync, spawnSync } from "node:child_process"
import { fileURLToPath, pathToFileURL } from "node:url"
import path from "node:path"

const taskDir = path.dirname(fileURLToPath(import.meta.url))
const root = path.resolve(taskDir, "..")

// Make the contract self-contained: the runner command only registers the
// TS loader; the tested entry is the compiled bundle produced by build.cjs
// (same convention as task_support/baseline.mjs).
execFileSync(process.execPath, [path.join(taskDir, "build.cjs")], {
	cwd: root,
	stdio: "inherit"
})

const immerUrl = pathToFileURL(path.join(root, ".task-build", "immer.js")).href
const {
	produce,
	produceWithPatches,
	applyPatches,
	createDraft,
	finishDraft,
	enablePatches,
	enableMovePatches
} = await import(immerUrl)

enablePatches()
enableMovePatches()

const hasOwn = Object.prototype.hasOwnProperty

/**
 * Compares two arrays slot by slot: length, hasOwnProperty hole-ness and the
 * exact referenced value (so object identity and explicit undefined are
 * preserved). `label` prefixes every failure message.
 */
function assertSlots(assert, actual, expected, label) {
	assert.strictEqual(
		actual.length,
		expected.length,
		`${label}: length ${actual.length} !== ${expected.length}`
	)
	for (let i = 0; i < expected.length; i++) {
		const actualHas = hasOwn.call(actual, i)
		const expectedHas = hasOwn.call(expected, i)
		assert.strictEqual(
			actualHas,
			expectedHas,
			`${label}: slot ${i} hasOwnProperty mismatch (actual=${actualHas}, expected=${expectedHas})`
		)
		if (expectedHas) {
			assert.strictEqual(
				actual[i],
				expected[i],
				`${label}: slot ${i} must be the same reference/value`
			)
		}
	}
}

/** Returns a plain description of an array's slots for diagnostics. */
function slotReport(arr) {
	return Array.from({length: arr.length}, (_, i) =>
		hasOwn.call(arr, i)
			? arr[i] && typeof arr[i] === "object"
				? `obj:${arr[i].id ?? arr[i].name ?? "?"}`
				: JSON.stringify(arr[i])
			: "<hole>"
	)
}

export default async function contracts({assert, check}) {
	// -----------------------------------------------------------------------
	// 1. API surface and direct move-patch encoding
	// -----------------------------------------------------------------------
	check(typeof enableMovePatches === "function", "enableMovePatches must be exported")
	check(typeof produceWithPatches === "function", "produceWithPatches must be exported")
	check(typeof applyPatches === "function", "applyPatches must be exported")

	// -----------------------------------------------------------------------
	// 2. Same-array RIGHT move carrying holes, explicit undefined and
	//    duplicate object references — forward + inverse round-trip.
	// -----------------------------------------------------------------------
	{
		const dup = {id: "dup", n: 7}
		const b0 = {id: "b0"}
		const b2 = {id: "b2"}
		const b7 = {id: "b7"}
		const tail = "tail"
		const base = {
			doc: {title: "editor"},
			blocks: (() => {
				const a = []
				a[0] = b0 // outside segment, before
				// a[1] is a sparse hole
				a[2] = b2
				a[3] = undefined // explicit own undefined
				a[4] = dup
				a[5] = dup // duplicate reference inside the segment
				a[6] = tail
				a[7] = b7 // outside segment, after
				return a
			})()
		}

		const [next, patches, inverse] = produceWithPatches(base, d => {
			// Segment [1, 6): hole, b2, explicit undefined, dup, dup.
			// Target insertion index 8 = append, in PRE-move coordinates.
			d.blocks.move({
				fromPath: ["blocks"],
				fromIndex: 1,
				count: 5,
				toPath: ["blocks"],
				toIndex: 8
			})
		})

		// Expected permutation (right move with adjustment):
		// [b0] + [tail, b7] + [hole, b2, undefined, dup, dup]
		const expected = [b0, tail, b7, , b2, undefined, dup, dup] // eslint-disable-line no-sparse-arrays
		assertSlots(assert, next.blocks, expected, "right-move result")
		assert.strictEqual(next.blocks.length, 8, "right-move length preserved")
		assert.ok(!hasOwn.call(next.blocks, 3), "hole must move with its slot (index 3)")
		assert.ok(hasOwn.call(next.blocks, 5), "explicit undefined must remain an own slot (index 5)")
		assert.strictEqual(next.blocks[5], undefined, "explicit undefined value")
		assert.strictEqual(next.blocks[6], dup, "duplicate ref slot A")
		assert.strictEqual(next.blocks[7], dup, "duplicate ref slot B")
		assert.strictEqual(next.blocks[6], next.blocks[7], "duplicate references stay identical")
		assert.strictEqual(next.blocks[0], b0, "unchanged prefix identity")
		assert.strictEqual(next.blocks[1], tail, "gap element shifts left (primitive)")
		assert.strictEqual(next.blocks[2], b7, "gap element shifts left (object identity)")
		assert.strictEqual(next.doc.title, "editor", "sibling object untouched")

		// The patch directly expresses the move — one op, no segment copy.
		assert.strictEqual(patches.length, 1, "pure move yields exactly one forward patch")
		assert.strictEqual(patches[0].op, "move", "forward patch op is move")
		assert.deepStrictEqual(patches[0].from, ["blocks", 1], "forward from = source path + start")
		assert.deepStrictEqual(patches[0].path, ["blocks", 8], "forward path = target path + insertion index")
		assert.strictEqual(patches[0].count, 5, "forward count")
		check(patches[0].value === undefined, "move patch carries no copied value")
		check(!("value" in patches[0]), "move patch has no value field")
		assert.strictEqual(inverse.length, 1, "one inverse patch")
		assert.strictEqual(inverse[0].op, "move", "inverse patch op is move")
		// Forward final segment starts at 8 - 5 = 3; restoring insertion is 1.
		assert.deepStrictEqual(inverse[0].from, ["blocks", 3], "inverse from points at final segment start")
		assert.deepStrictEqual(inverse[0].path, ["blocks", 1], "inverse path restores original insertion")
		assert.strictEqual(inverse[0].count, 5, "inverse count")

		// Apply forward patches to the ORIGINAL input and compare slot-by-slot
		// (holes and references, not JSON).
		const fwd = applyPatches(base, patches)
		assertSlots(assert, fwd.blocks, next.blocks, "apply forward patches")
		assert.strictEqual(fwd.blocks[6], dup, "forward-applied duplicate identity")
		assert.strictEqual(fwd.blocks[7], dup, "forward-applied duplicate identity pair")

		// Apply inverse patches to the finalized next state and recover the
		// original hole/undefined/reference layout exactly.
		const back = applyPatches(next, inverse)
		assertSlots(assert, back.blocks, base.blocks, "apply inverse patches")
		assert.ok(!hasOwn.call(back.blocks, 1), "inverse restores sparse hole at index 1")
		assert.ok(hasOwn.call(back.blocks, 3), "inverse restores explicit undefined slot at index 3")
		assert.strictEqual(back.blocks[3], undefined, "inverse restores explicit undefined value")
		assert.strictEqual(back.blocks[4], dup, "inverse restores dup reference A")
		assert.strictEqual(back.blocks[5], dup, "inverse restores dup reference B")
		assert.strictEqual(back.blocks[4], back.blocks[5], "dup identity survives inverse")
		assert.strictEqual(back.blocks[4], base.blocks[4], "reference relationship to original fixture")
	}

	// -----------------------------------------------------------------------
	// 3. Same-array LEFT move (object identity + patch coordinates)
	// -----------------------------------------------------------------------
	{
		const A = {id: "a"}
		const B = {id: "b"}
		const C = {id: "c"}
		const D = {id: "d"}
		const E = {id: "e"}
		const base = {list: [A, B, C, D, E]}

		const [next, patches, inverse] = produceWithPatches(base, d => {
			d.list.move({fromPath: ["list"], fromIndex: 3, count: 2, toPath: ["list"], toIndex: 1})
		})

		assert.deepStrictEqual(
			next.list.map(x => x.id),
			["a", "d", "e", "b", "c"],
			"left move order [a,d,e,b,c]"
		)
		assert.strictEqual(next.list[1], D, "moved D keeps identity at final index 1")
		assert.strictEqual(next.list[2], E, "moved E keeps identity at final index 2")
		assert.strictEqual(next.list[3], B, "gap B shifted to index 3")

		assert.deepStrictEqual(patches, [
			{op: "move", from: ["list", 3], path: ["list", 1], count: 2}
		], "left move patch uses pre-move coordinates verbatim")
		assert.deepStrictEqual(inverse, [
			{op: "move", from: ["list", 1], path: ["list", 5], count: 2}
		], "left move inverse coordinates")

		assert.deepStrictEqual(
			applyPatches(base, patches).list.map(x => x.id),
			["a", "d", "e", "b", "c"],
			"forward patch replay"
		)
		const back = applyPatches(next, inverse)
		assertSlots(assert, back.list, base.list, "left move inverse round-trip")
	}

	// -----------------------------------------------------------------------
	// 4. Same-array LEFT move of a segment that starts with a sparse hole
	// -----------------------------------------------------------------------
	{
		const a = {id: "a"}
		const c = {id: "c"}
		const d = {id: "d"}
		const base = {list: [a, , c, d]} // index 1 is a hole
		const [next, patches, inverse] = produceWithPatches(base, d => {
			d.list.move({fromPath: ["list"], fromIndex: 1, count: 2, toPath: ["list"], toIndex: 0})
		})
		// [hole, c] moved before a -> [hole, c, a, d]
		assert.strictEqual(next.list.length, 4)
		assert.ok(!hasOwn.call(next.list, 0), "hole moves to index 0")
		assert.strictEqual(next.list[1], c, "c at index 1")
		assert.strictEqual(next.list[2], a, "a shifted to index 2")
		assert.strictEqual(next.list[3], d, "d stays at index 3")
		assert.strictEqual(patches[0].op, "move")
		const back = applyPatches(next, inverse)
		assertSlots(assert, back.list, base.list, "holey left-move inverse")
		assert.ok(!hasOwn.call(back.list, 1), "hole restored at original index 1")
	}

	// -----------------------------------------------------------------------
	// 5. Rightward same-array index adjustment (the required折算)
	// -----------------------------------------------------------------------
	{
		const base = {list: [0, 1, 2, 3, 4]}
		const [next, patches] = produceWithPatches(base, d => {
			// Move [1,2] to pre-move insertion index 4 (before old element 4).
			d.list.move({fromPath: ["list"], fromIndex: 1, count: 2, toPath: ["list"], toIndex: 4})
		})
		// Correct adjustment yields [0, 3, 1, 2, 4] (a naive splice without
		// subtracting the removed count would misplace the segment).
		assert.deepStrictEqual(next.list, [0, 3, 1, 2, 4], "right move adjusted order")
		assert.deepStrictEqual(patches[0].path, ["list", 4], "patch keeps caller pre-move target index")
		assert.deepStrictEqual(applyPatches(base, patches).list, [0, 3, 1, 2, 4], "adjusted patch replay")

		const base2 = {list: [0, 1, 2, 3, 4]}
		const [next2, patches2] = produceWithPatches(base2, d => {
			d.list.move(["list", 1, 2, "list", 5]) // positional args + append
		})
		assert.deepStrictEqual(next2.list, [0, 3, 4, 1, 2], "positional right append order")
		assert.deepStrictEqual(patches2[0].from, ["list", 1])
		assert.deepStrictEqual(patches2[0].path, ["list", 5])
	}

	// -----------------------------------------------------------------------
	// 6. Target inside the moved range is a no-op (structural sharing kept)
	// -----------------------------------------------------------------------
	for (const target of [1, 2, 3, 4]) {
		const base = {list: [{id: "a"}, {id: "b"}, {id: "c"}, {id: "d"}, {id: "e"}]}
		const [next, patches] = produceWithPatches(base, d => {
			d.list.move({fromPath: ["list"], fromIndex: 1, count: 3, toPath: ["list"], toIndex: target})
		})
		assert.strictEqual(next, base, `no-op target ${target}: result is the original state`)
		assert.strictEqual(patches.length, 0, `no-op target ${target}: no patches`)
	}
	{
		// count === 0 is also a no-op.
		const base = {list: [1, 2, 3]}
		const [next, patches] = produceWithPatches(base, d => {
			d.list.move({fromPath: ["list"], fromIndex: 0, count: 0, toPath: ["list"], toIndex: 0})
		})
		assert.strictEqual(next, base, "count 0 is a no-op")
		assert.strictEqual(patches.length, 0, "count 0 emits no patches")
	}

	// -----------------------------------------------------------------------
	// 7. Cross-array move, including a hole in the moved segment
	// -----------------------------------------------------------------------
	{
		const s0 = {id: "s0"}
		const s2 = {id: "s2"}
		const t0 = {id: "t0"}
		const t1 = {id: "t1"}
		const base = {
			source: [s0, , s2], // index 1 hole; segment [1,3) = [hole, s2]
			target: [t0, t1]
		}
		const [next, patches, inverse] = produceWithPatches(base, d => {
			d.move({
				fromPath: "source", // dot-string path accepted
				fromIndex: 1,
				count: 2,
				toPath: "target",
				toIndex: 0
			})
		})

		assert.deepStrictEqual(patches, [
			{op: "move", from: ["source", 1], path: ["target", 0], count: 2}
		], "cross-array move patch")
		assert.deepStrictEqual(inverse, [
			{op: "move", from: ["target", 0], path: ["source", 1], count: 2}
		], "cross-array inverse patch")

		// Source compacted to [s0]; target = [hole, s2, t0, t1].
		assert.strictEqual(next.source.length, 1, "source shrinks")
		assert.strictEqual(next.source[0], s0, "source keeps s0")
		assert.strictEqual(next.target.length, 4, "target grows")
		assert.ok(!hasOwn.call(next.target, 0), "hole crosses arrays as a hole")
		assert.strictEqual(next.target[1], s2, "moved object identity across arrays")
		assert.strictEqual(next.target[2], t0, "target prefix element shifts")
		assert.strictEqual(next.target[3], t1, "target suffix element stays")

		const fwd = applyPatches(base, patches)
		assertSlots(assert, fwd.source, next.source, "cross forward source")
		assertSlots(assert, fwd.target, next.target, "cross forward target")

		const back = applyPatches(next, inverse)
		assertSlots(assert, back.source, base.source, "cross inverse source")
		assertSlots(assert, back.target, base.target, "cross inverse target")
		assert.ok(!hasOwn.call(back.source, 1), "cross inverse restores source hole")
		assert.strictEqual(back.source[2], s2, "cross inverse restores s2 identity")
	}

	// -----------------------------------------------------------------------
	// 8. Move followed by editing a moved child: nested patch points at the
	//    FINAL position and patch ordering supports replay.
	// -----------------------------------------------------------------------
	{
		const base = {
			list: [
				{id: "a", v: 1},
				{id: "b", v: 2},
				{id: "c", v: 3},
				{id: "d", v: 4}
			]
		}
		const [next, patches, inverse] = produceWithPatches(base, d => {
			// [a,b] appended after [c,d] -> [c,d,a,b]; b lands at final index 3.
			d.list.move({fromPath: ["list"], fromIndex: 0, count: 2, toPath: ["list"], toIndex: 4})
			d.list[3].v = 99
		})

		assert.deepStrictEqual(
			next.list.map(x => [x.id, x.v]),
			[["c", 3], ["d", 4], ["a", 1], ["b", 99]],
			"move then edit lands on the relocated child"
		)

		const moveIndex = patches.findIndex(p => p.op === "move")
		const nestedIndex = patches.findIndex(p => p.op === "replace" &&
			Array.isArray(p.path) && p.path.join("/") === "list/3/v")
		assert.ok(moveIndex >= 0, "forward list contains the move patch")
		assert.ok(nestedIndex >= 0, "forward list contains the nested final-path replace")
		assert.ok(moveIndex < nestedIndex, "move patch precedes the nested patch for replay order")
		assert.deepStrictEqual(patches[nestedIndex], {
			op: "replace", path: ["list", 3, "v"], value: 99
		}, "nested patch points at FINAL index 3 (not stale index 1)")

		const invNested = inverse.findIndex(p => p.op === "replace" && p.path.join("/") === "list/3/v")
		const invMove = inverse.findIndex(p => p.op === "move")
		assert.ok(invNested >= 0 && invMove >= 0, "inverse contains nested inverse and move inverse")
		assert.ok(invNested < invMove, "inverse applies child-edit undo before relocation undo")

		assert.deepStrictEqual(applyPatches(base, patches), next, "forward batch (move+ nested) replays")
		assert.deepStrictEqual(applyPatches(next, inverse), base, "inverse batch restores base values")
	}

	// Left-move variant of the child-edit integration.
	{
		const base = {list: [{id: "a", v: 1}, {id: "b", v: 2}, {id: "c", v: 3}, {id: "d", v: 4}]}
		const [next, patches] = produceWithPatches(base, d => {
			d.list.move({fromPath: ["list"], fromIndex: 3, count: 1, toPath: ["list"], toIndex: 0})
			d.list[0].v = 5
		})
		assert.deepStrictEqual(next.list.map(x => [x.id, x.v]), [["d", 5], ["a", 1], ["b", 2], ["c", 3]])
		const nested = patches.find(p => p.op === "replace" && p.path.join("/") === "list/0/v")
		check(!!nested, "left-move child edit produces nested patch at final index 0")
		assert.deepStrictEqual(applyPatches(base, patches), next, "left move+edit replay")
	}

	// -----------------------------------------------------------------------
	// 9. Batch atomicity: an illegal later patch rejects before the input is
	//    modified — no half-completed move.
	// -----------------------------------------------------------------------
	{
		const input = {list: [10, , 30, 40]} // hole at index 1
		const jsonBefore = JSON.stringify(input)
		const movePatch = {op: "move", from: ["list", 0], path: ["list", 2], count: 1}
		const illegalAfter = {op: "replace", path: ["list", 99, "x"], value: 1}

		assert.throws(
			() => applyPatches(input, [movePatch, illegalAfter]),
			/path doesn't resolve|Cannot apply patch|Invalid array move/,
			"batch with illegal subsequent patch must throw"
		)

		assert.strictEqual(input.list.length, 4, "input length untouched after failed batch")
		assert.ok(!hasOwn.call(input.list, 1), "input hole preserved after failed batch")
		assert.strictEqual(input.list[0], 10, "input slot 0 untouched")
		assert.strictEqual(input.list[2], 30, "input slot 2 untouched")
		assert.strictEqual(input.list[3], 40, "input slot 3 untouched")
		assert.strictEqual(JSON.stringify(input), jsonBefore, "input JSON snapshot unchanged")
	}
	{
		// An illegal move range must also reject before any slot is written.
		const input = {list: [1, 2, 3]}
		const jsonBefore = JSON.stringify(input)
		assert.throws(
			() => applyPatches(input, [{op: "move", from: ["list", 0], path: ["list", 0], count: 9}]),
			/outside array length|Invalid array move/,
			"out-of-range move patch throws"
		)
		assert.deepStrictEqual(input.list, [1, 2, 3], "input unchanged after illegal move")
		assert.strictEqual(JSON.stringify(input), jsonBefore)
	}
	{
		// A move patch with an unresolvable source path throws and keeps input.
		const input = {list: [1, 2, 3]}
		assert.throws(
			() => applyPatches(input, [{op: "move", from: ["missing", 0], path: ["list", 0], count: 1}]),
			/Cannot apply patch|Cannot resolve move path|path doesn't resolve/
		)
		assert.deepStrictEqual(input.list, [1, 2, 3])
	}

	// -----------------------------------------------------------------------
	// 10. Legacy add/remove/replace format still works; move is opt-in.
	// -----------------------------------------------------------------------
	{
		const base = {list: [1, 2], label: "a"}
		const [next, patches, inverse] = produceWithPatches(base, d => {
			d.list.push(3)
			d.list[0] = 10
			d.label = "b"
		})
		assert.deepStrictEqual(next, {list: [10, 2, 3], label: "b"})
		check(patches.length >= 3, "legacy mutations emit patches")
		for (const p of patches) {
			check(p.op === "add" || p.op === "replace" || p.op === "remove", `legacy op supported: ${p.op}`)
			check(p.op !== "move", "legacy recipe never emits move")
		}
		assert.deepStrictEqual(applyPatches(base, patches), next, "legacy patches replay")
		assert.deepStrictEqual(applyPatches(next, inverse), base, "legacy inverse round-trip")
	}
	{
		// Real child process with only enablePatches(): draft.move absent and
		// only legacy ops are generated.
		const child = spawnSync(
			process.execPath,
			["--import", path.join(taskDir, "loader.mjs"), path.join(taskDir, "move-optin-check.mjs")],
			{cwd: root, encoding: "utf8"}
		)
		assert.strictEqual(child.status, 0, `opt-in child process failed:\n${child.stderr}\n${child.stdout}`)
		assert.match(child.stdout, /MOVE_OPTIN_CHILD_OK/, "opt-in child marker")
	}

	// -----------------------------------------------------------------------
	// 11. Plain produce (no patch listener) supports the move API too.
	// -----------------------------------------------------------------------
	{
		const base = {list: [{id: "a"}, {id: "b"}, {id: "c"}]}
		const next = produce(base, d => {
			d.list.move({fromPath: ["list"], fromIndex: 0, count: 1, toPath: ["list"], toIndex: 3})
		})
		assert.deepStrictEqual(next.list.map(x => x.id), ["b", "c", "a"], "plain produce move result")
		assert.strictEqual(next.list[2], base.list[0], "identity through plain produce")
	}

	// -----------------------------------------------------------------------
	// 12. createDraft / finishDraft with a patch listener.
	// -----------------------------------------------------------------------
	{
		const base = {list: [{id: "a"}, {id: "b"}, {id: "c"}, {id: "d"}]}
		const draft = createDraft(base)
		let captured = null
		draft.list.move({fromPath: ["list"], fromIndex: 1, count: 2, toPath: ["list"], toIndex: 4})
		const next = finishDraft(draft, (p, ip) => {
			captured = {p, ip}
		})
		assert.deepStrictEqual(next.list.map(x => x.id), ["a", "d", "b", "c"], "manual draft move")
		assert.ok(captured && captured.p.some(p => p.op === "move"), "finishDraft listener gets move patch")
		assert.ok(captured && captured.ip.some(p => p.op === "move"), "finishDraft listener gets inverse move")
		const back = applyPatches(next, captured.ip)
		assert.deepStrictEqual(back.list.map(x => x.id), ["a", "b", "c", "d"], "manual draft inverse replay")
	}

	// -----------------------------------------------------------------------
	// 13. Multiple moves in one producer replay in call order.
	// -----------------------------------------------------------------------
	{
		const base = {list: [0, 1, 2, 3, 4, 5]}
		const [next, patches, inverse] = produceWithPatches(base, d => {
			d.list.move({fromPath: ["list"], fromIndex: 0, count: 1, toPath: ["list"], toIndex: 6}) // 0 -> end
			d.list.move({fromPath: ["list"], fromIndex: 0, count: 1, toPath: ["list"], toIndex: 6}) // current head -> end
		})
		// First: [1,2,3,4,5,0]. Second moves head 1 to end: [2,3,4,5,0,1].
		assert.deepStrictEqual(next.list, [2, 3, 4, 5, 0, 1], "two sequential moves")
		assert.strictEqual(patches.filter(p => p.op === "move").length, 2, "two move patches")
		assert.deepStrictEqual(applyPatches(base, patches), next, "multi-move forward replay")
		assert.deepStrictEqual(applyPatches(next, inverse), base, "multi-move inverse replay")
	}

	// Last sanity check: the report helper is wired and slots are inspectable.
	check(Array.isArray(slotReport([1, , 3])), "slot report helper works")
}
