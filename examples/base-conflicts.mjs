import {pathToFileURL} from "node:url"
import {installDOM} from "../task_support/dom.mjs"
import {MergeView} from "../.task-build/index.js"

// The shared common version. A and B are both derived from it.
const BASE = "abcdef\n"
// A changes base "bc" (offsets 1..3) into "XX", keeping "def".
const BEFORE_A = "aXXdef\n"
// B changes base "cd" (offsets 2..4) into "YY" and the later "f"
// (offset 5) into "Z" (a unilateral edit that must survive).
const BEFORE_B = "abYYeZ\n"

/**
 * Drive the canonical base-conflict example with the real
 * DOM/EditorView-backed MergeView and resolve the single overlapping
 * group by keeping side A ("保留左侧" in the default a-b orientation).
 *
 * The conflict covers base offsets [1, 4) ("bcd"). Accepting A replaces
 * B's conflict interval [1, 4) ("bYY") with A's conflict content
 * [1, 3) ("XX"), so B becomes "aXXeZ\n": the overlapping group is
 * resolved while B's unilateral f -> Z edit at offset 5 is untouched.
 *
 * Returns the before/after documents and the number of conflicts left
 * in the view after the acceptance.
 */
export async function runDemo() {
  const window = installDOM()
  let view
  try {
    view = new MergeView({
      base: BASE,
      a: {doc: BEFORE_A},
      b: {doc: BEFORE_B},
      parent: document.body
    })

    const beforeA = view.a.state.doc.toString()
    const beforeB = view.b.state.doc.toString()

    // Exactly one base conflict (the A1/B1 overlap); B's Z edit is a
    // single-side change and is not part of the conflict.
    if (view.conflicts.length !== 1)
      throw new Error(`expected one base conflict, got ${view.conflicts.length}`)

    // The same path the "保留左侧" button uses.
    const accepted = view.acceptConflict(0, "a")
    if (!accepted) throw new Error("acceptConflict(0, 'a') failed")

    const afterA = view.a.state.doc.toString()
    const afterB = view.b.state.doc.toString()
    const remaining = view.conflicts.length

    console.log("[base-conflicts demo]")
    console.log("  base   =", JSON.stringify(BASE))
    console.log("  before A =", JSON.stringify(beforeA), " before B =", JSON.stringify(beforeB))
    console.log("  after  A =", JSON.stringify(afterA), " after  B =", JSON.stringify(afterB))
    console.log("  remaining conflicts =", remaining)

    return {beforeA, beforeB, afterA, afterB, remaining}
  } finally {
    view?.destroy()
    await window.happyDOM.close()
  }
}

// Allow `node examples/base-conflicts.mjs` to run the demo directly.
if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  runDemo().then(result => {
    console.log("DEMO_RESULT", JSON.stringify(result))
  }).catch(err => {
    console.error(err)
    process.exitCode = 1
  })
}
