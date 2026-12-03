// Runs in a separate process with ONLY the patches plugin enabled, to prove
// the array move API and move patch format are strictly opt-in.
import assert from "node:assert/strict"

const root = new URL("../", import.meta.url)
const { produce, produceWithPatches, enablePatches } = await import(
	new URL(".task-build/immer.js", root).href
)

enablePatches()

const base = { list: [{ id: "a" }, { id: "b" }, { id: "c" }], label: "x" }

// Without enableMovePatches the draft must not expose the auxiliary API.
produce(base, d => {
	assert.equal(typeof d.move, "undefined", "draft.move must be absent without enableMovePatches")
	assert.equal(typeof d.list.move, "undefined", "array draft must not expose move either")
	d.list.push({ id: "d" })
})

// Ordinary mutations keep producing the legacy add/replace/remove format.
const [next, patches] = produceWithPatches(base, d => {
	d.list.push({ id: "d" })
	d.label = "y"
	d.list[0].id = "A"
})

assert.equal(next.list.length, 4)
assert.ok(patches.length > 0)
for (const patch of patches) {
	assert.ok(
		patch.op === "add" || patch.op === "replace" || patch.op === "remove",
		`legacy patch op expected, got ${patch.op}`
	)
	assert.ok(patch.op !== "move", "no move patch without the move option")
}

console.log("MOVE_OPTIN_CHILD_OK assertions=6")
