// Base-aware MergeView conflict tests.
//
// The runner (task_support/run.mjs target) imports this module and calls
// each exported group with a Node `assert` object (a counting proxy).
// `projection` exercises the pure UTF-16 coordinate projection;
// `interaction` drives the real happy-dom DOM and CodeMirror EditorView;
// `precision` forces the diff budget to fall back to the crude path.

import {installDOM} from "../task_support/dom.mjs"
import {MergeView, analyzeBaseConflicts} from "../.task-build/index.js"

const BASE = "abcdef\n"
const A_CANON = "aXXdef\n"
const B_CANON = "abYYeZ\n"

const TRANS_BASE = "0123456789"
const TRANS_A = TRANS_BASE.slice(0, 1) + "AAA" + TRANS_BASE.slice(4, 5) + "CCC" + TRANS_BASE.slice(8)
const TRANS_B = TRANS_BASE.slice(0, 3) + "BBB" + TRANS_BASE.slice(6)

const GAP_BASE = "aceg"
const GAP_A = "aXcPeg"
const GAP_B = "aYcQeg"

function click(window, element) {
  element.dispatchEvent(new window.MouseEvent("click", {bubbles: true, cancelable: true}))
}

function mousedown(window, element) {
  element.dispatchEvent(new window.MouseEvent("mousedown", {bubbles: true, cancelable: true}))
}

/// Pure projection / grouping / equality tests (no DOM).
export async function projection(assert) {
  // --- The canonical character example from the task statement. ---
  const canonical = analyzeBaseConflicts(BASE, A_CANON, B_CANON)
  assert.equal(canonical.precise, true, "canonical projection is precise")
  assert.equal(canonical.conflicts.length, 1, "canonical has exactly one conflict group")
  const c = canonical.conflicts[0]
  assert.deepEqual(
    {baseFrom: c.baseFrom, baseTo: c.baseTo, fromA: c.fromA, toA: c.toA, fromB: c.fromB, toB: c.toB},
    {baseFrom: 1, baseTo: 4, fromA: 1, toA: 3, fromB: 1, toB: 4},
    "canonical group covers base bcd with the expected half-open side ranges"
  )
  assert.equal(BASE.slice(c.baseFrom, c.baseTo), "bcd", "base group text is bcd")
  assert.equal(A_CANON.slice(c.fromA, c.toA), "XX", "A replacement range is the XX edit")
  assert.equal(B_CANON.slice(c.fromB, c.toB), "bYY", "B replacement range is bYY")

  // The unilateral f -> Z edit on B must not create/join a conflict.
  assert.ok(!canonical.conflicts.some(x => x.baseFrom === 5 && x.baseTo === 6),
    "B's unilateral Z edit stays outside conflict groups")

  // Slice-copy acceptance of A yields exactly the mandated B document,
  // keeping the adjacent unilateral Z modification.
  const resolvedB = B_CANON.slice(0, c.fromB) + A_CANON.slice(c.fromA, c.toA) + B_CANON.slice(c.toB)
  assert.equal(resolvedB, "aXXeZ\n", "keeping A produces aXXeZ with Z preserved")
  const afterAccept = analyzeBaseConflicts(BASE, A_CANON, resolvedB)
  assert.equal(afterAccept.conflicts.length, 0, "the accepted group no longer conflicts")

  // --- Endpoint-only contact is not an association. ---
  const touch = analyzeBaseConflicts("abcd", "aXcd", "abYd")
  assert.equal(touch.conflicts.length, 0, "intervals touching only at an endpoint are not associated")

  // --- Same-gap different insertions are a conflict. ---
  const gap = analyzeBaseConflicts("ac", "aXc", "aYc")
  assert.equal(gap.conflicts.length, 1, "same-position insertions form one conflict")
  assert.deepEqual(
    [gap.conflicts[0].baseFrom, gap.conflicts[0].baseTo,
     gap.conflicts[0].fromA, gap.conflicts[0].toA,
     gap.conflicts[0].fromB, gap.conflicts[0].toB],
    [1, 1, 1, 2, 1, 2],
    "gap insertion ranges are the two inserted characters"
  )
  const gapKeptA = "ac".slice(0, 1) + "X" + "ac".slice(1)
  assert.equal(gapKeptA, "aXc")
  assert.equal(analyzeBaseConflicts("ac", "aXc", "aXc").conflicts.length, 0,
    "choosing one identical insertion removes the gap conflict")

  // --- Identical bilateral edits are not conflicts. ---
  const same = analyzeBaseConflicts("abc", "aXc", "aXc")
  assert.equal(same.conflicts.length, 0, "identical bilateral edits do not enter conflict navigation")

  // --- Transitive cross-side association chains into one group. ---
  const trans = analyzeBaseConflicts(TRANS_BASE, TRANS_A, TRANS_B)
  assert.equal(trans.precise, true)
  assert.equal(trans.conflicts.length, 1, "A1-B-A2 chain collapses to a single transitive group")
  assert.deepEqual(
    {baseFrom: trans.conflicts[0].baseFrom, baseTo: trans.conflicts[0].baseTo,
     fromA: trans.conflicts[0].fromA, toA: trans.conflicts[0].toA,
     fromB: trans.conflicts[0].fromB, toB: trans.conflicts[0].toB},
    {baseFrom: 1, baseTo: 8, fromA: 1, toA: 8, fromB: 1, toB: 6},
    "transitive group base extent is the minimal covered range [1,8)"
  )
  assert.equal(TRANS_A.slice(trans.conflicts[0].fromA, trans.conflicts[0].toA), "AAA4CCC")
  assert.equal(TRANS_B.slice(trans.conflicts[0].fromB, trans.conflicts[0].toB), "12BBB")

  // --- Single-side edits relative to base are not conflicts. ---
  const unilateral = analyzeBaseConflicts(BASE, A_CANON, BASE)
  assert.equal(unilateral.conflicts.length, 0, "only A edited -> no conflict")
}

/// Real DOM + EditorView interaction tests.
export async function interaction(assert) {
  const window = installDOM()
  const views = []
  try {
    // ===== Canonical example through the real MergeView API =====
    const view = new MergeView({base: BASE, a: {doc: A_CANON}, b: {doc: B_CANON}, parent: document.body})
    views.push(view)
    assert.equal(view.conflictsPrecise, true, "view reports precise projection")
    assert.equal(view.conflicts.length, 1, "view exposes one conflict")
    assert.equal(typeof view.acceptConflict, "function", "acceptConflict is public")
    assert.equal(typeof view.goToConflict, "function", "goToConflict is public")
    const c0 = view.conflicts[0]
    assert.deepEqual([c0.fromA, c0.toA, c0.fromB, c0.toB], [1, 3, 1, 4], "view conflict ranges match projection")
    assert.equal(view.a.contentDOM.getAttribute("contenteditable"), "true", "editor A stays editable")
    assert.equal(view.b.contentDOM.getAttribute("contenteditable"), "true", "editor B stays editable")

    // The overlapping groups are marked inside the real editor DOM.
    const markA = view.a.dom.querySelectorAll(".cm-baseConflict")
    const markB = view.b.dom.querySelectorAll(".cm-baseConflict")
    assert.equal(markA.length, 1, "editor A renders one conflict range mark")
    assert.equal(markB.length, 1, "editor B renders one conflict range mark")
    assert.equal(markA[0].getAttribute("data-conflict-index"), "0", "A mark carries the conflict index")
    assert.equal(markB[0].getAttribute("data-conflict-index"), "0", "B mark carries the conflict index")
    assert.ok(view.a.dom.querySelector(".cm-baseConflictLine"), "A conflict line is highlighted")

    // Bidirectional navigation with a single group always lands on its start.
    assert.equal(view.goToConflict(1, "a"), true, "forward navigation returns true")
    assert.equal(view.a.state.selection.main.head, c0.fromA, "A cursor folds to the group start")
    assert.equal(view.goToConflict(-1, "a"), true, "backward navigation returns true")
    assert.equal(view.a.state.selection.main.head, c0.fromA, "single group selects its start again")
    assert.equal(view.goToConflict(1, "b"), true, "B-side navigation returns true")
    assert.equal(view.b.state.selection.main.head, c0.fromB, "B cursor folds to B group start")

    // The accessible keep-left button routes through acceptConflict.
    const leftBtn = view.dom.querySelector('button[data-conflict-index="0"][data-conflict-accept="left"]')
    assert.ok(leftBtn, "keep-left button is rendered")
    assert.match(leftBtn.getAttribute("aria-label") || "", /保留左侧/, "keep-left button has an accessible name")
    assert.equal(leftBtn.dataset.acceptSide, "a", "default orientation left button keeps document A")

    let apiCalls = 0
    const originalAccept = view.acceptConflict.bind(view)
    view.acceptConflict = (index, side) => { apiCalls++; return originalAccept(index, side) }
    click(window, leftBtn)
    assert.equal(apiCalls, 1, "button click uses the same acceptConflict path")
    assert.equal(view.a.state.doc.toString(), A_CANON, "chosen side A is unchanged")
    assert.equal(view.b.state.doc.toString(), "aXXeZ\n", "keeping A rewrites B to aXXeZ and keeps Z")
    assert.equal(view.conflicts.length, 0, "resolved canonical conflict disappears from navigation")
    assert.equal(view.dom.querySelectorAll("button[data-conflict-accept]").length, 0, "accept buttons are removed after resolution")
    assert.equal(view.a.dom.querySelectorAll(".cm-baseConflict").length, 0, "A conflict marks are cleared after resolution")
    assert.equal(view.b.dom.querySelectorAll(".cm-baseConflict").length, 0, "B conflict marks are cleared after resolution")
    view.destroy()
    views.pop()

    // ===== Two gap-insertion conflicts: cyclic two-direction navigation =====
    const gaps = new MergeView({base: GAP_BASE, a: {doc: GAP_A}, b: {doc: GAP_B}, parent: document.body})
    views.push(gaps)
    assert.equal(gaps.conflicts.length, 2, "two same-gap insertion conflicts are detected")
    const [g0, g1] = gaps.conflicts
    assert.equal(g0.baseFrom, 1)
    assert.equal(g1.baseFrom, 2)
    assert.equal(gaps.a.state.selection.main.head, 0, "A starts with the main cursor at 0")

    assert.equal(gaps.goToConflict(1, "a"), true)
    assert.equal(gaps.a.state.selection.main.head, g0.fromA, "next from cursor 0 -> first group start")
    assert.equal(gaps.goToConflict(1, "a"), true)
    assert.equal(gaps.a.state.selection.main.head, g1.fromA, "cursor inside group 0 skips to group 1")
    assert.equal(gaps.goToConflict(1, "a"), true)
    assert.equal(gaps.a.state.selection.main.head, g0.fromA, "forward cycles back to group 0")
    assert.equal(gaps.goToConflict(-1, "a"), true)
    assert.equal(gaps.a.state.selection.main.head, g1.fromA, "backward from group 0 skips to group 1")
    assert.equal(gaps.goToConflict(-1, "a"), true)
    assert.equal(gaps.a.state.selection.main.head, g0.fromA, "backward cycles to group 0")
    assert.equal(gaps.goToConflict(1, "b"), true)
    assert.equal(gaps.b.state.selection.main.head, g0.fromB, "B-side navigation uses B coordinates")

    // Accepting the second gap insertion via its right/left button removes that conflict.
    const secondLeft = gaps.dom.querySelector('button[data-conflict-index="1"][data-conflict-accept="left"]')
    assert.ok(secondLeft, "second conflict keep-left button exists")
    click(window, secondLeft)
    assert.equal(gaps.b.state.doc.toString(), "aYcPeg", "keeping A's P insertion replaces B's Q")
    assert.equal(gaps.conflicts.length, 1, "the accepted gap conflict disappears, the other remains")
    assert.equal(gaps.conflicts[0].baseFrom, 1, "remaining conflict is the X/Y gap")
    gaps.destroy()
    views.pop()

    // ===== Transitive group in a real view + button acceptance =====
    const chain = new MergeView({base: TRANS_BASE, a: {doc: TRANS_A}, b: {doc: TRANS_B}, parent: document.body})
    views.push(chain)
    assert.equal(chain.conflicts.length, 1, "transitive chain is one conflict in the view")
    assert.deepEqual(
      [chain.conflicts[0].baseFrom, chain.conflicts[0].baseTo,
       chain.conflicts[0].fromA, chain.conflicts[0].toA,
       chain.conflicts[0].fromB, chain.conflicts[0].toB],
      [1, 8, 1, 8, 1, 6]
    )
    const chainLeft = chain.dom.querySelector('button[data-conflict-index="0"][data-conflict-accept="left"]')
    assert.ok(chainLeft)
    click(window, chainLeft)
    assert.equal(chain.a.state.doc.toString(), TRANS_A, "chain accept leaves A untouched")
    assert.equal(chain.b.state.doc.toString(), "0AAA4CCC6789", "chain accept copies A's grouped span into B")
    chain.destroy()
    views.pop()

    // ===== Identical results render no conflict UI =====
    const same = new MergeView({base: "abc", a: {doc: "aXc"}, b: {doc: "aXc"}, parent: document.body})
    views.push(same)
    assert.equal(same.conflicts.length, 0, "identical bilateral edits yield no view conflict")
    assert.equal(same.dom.querySelectorAll("button[data-conflict-accept]").length, 0)
    assert.match(same.dom.querySelector(".cm-baseConflictTitle").textContent || "", /没有需要人工选择/)
    same.destroy()
    views.pop()

    // ===== Normal input triggers regrouping (disappear then re-form) =====
    const regroup = new MergeView({base: BASE, a: {doc: A_CANON}, b: {doc: B_CANON}, parent: document.body})
    views.push(regroup)
    assert.equal(regroup.conflicts.length, 1)
    // Editing B through the normal dispatch path until it equals A resolves the group.
    regroup.b.dispatch({changes: {from: 0, to: regroup.b.state.doc.length, insert: A_CANON}, userEvent: "input.type"})
    assert.equal(regroup.b.state.doc.toString(), A_CANON, "normal edit updates B")
    assert.equal(regroup.conflicts.length, 0, "matching edit makes the old group disappear")
    // A further normal edit creates a new overlapping conflict.
    regroup.b.dispatch({changes: {from: 1, to: 3, insert: "YY"}, userEvent: "input.type"})
    assert.equal(regroup.b.state.doc.toString(), "aYYdef\n", "second normal edit lands")
    assert.equal(regroup.conflictsPrecise, true)
    assert.equal(regroup.conflicts.length, 1, "a new conflict forms after further editing")
    const reformBtn = regroup.dom.querySelector('button[data-conflict-accept]')
    assert.ok(reformBtn, "buttons are rebuilt for the regrouped conflict")
    click(window, reformBtn)
    assert.equal(regroup.b.state.doc.toString(), A_CANON, "reformed conflict is acceptable via the rebuilt button")
    assert.equal(regroup.conflicts.length, 0)
    regroup.destroy()
    views.pop()

    // ===== Plain unilateral differences are never navigable conflicts =====
    const unilateral = new MergeView({base: BASE, a: {doc: A_CANON}, b: {doc: BASE}, parent: document.body})
    views.push(unilateral)
    assert.equal(unilateral.conflicts.length, 0)
    assert.equal(unilateral.goToConflict(1, "a"), false, "no conflict navigation for one-side-only diffs")
    assert.equal(unilateral.acceptConflict(0, "a"), false, "accept on a missing index is false")
    unilateral.destroy()
    views.pop()

    // ===== Orientation reversal keeps position labels mapped to a/b =====
    const reversed = new MergeView({
      base: BASE, orientation: "b-a", a: {doc: A_CANON}, b: {doc: B_CANON}, parent: document.body
    })
    views.push(reversed)
    const editorsEl = reversed.dom.querySelector(".cm-mergeViewEditors")
    assert.equal(editorsEl.firstChild, reversed.b.dom.parentNode, "b-a orientation places B's wrapper on the left")
    const revLeft = reversed.dom.querySelector('button[data-conflict-index="0"][data-conflict-accept="left"]')
    assert.ok(revLeft, "reversed view renders a left keep button")
    assert.match(revLeft.getAttribute("aria-label") || "", /保留左侧/, "left label is position-based and clear")
    assert.equal(revLeft.dataset.acceptSide, "b", "left button in b-a orientation keeps document B")
    const revRight = reversed.dom.querySelector('button[data-conflict-index="0"][data-conflict-accept="right"]')
    assert.equal(revRight.dataset.acceptSide, "a", "right button in b-a orientation keeps document A")
    click(window, revLeft)
    assert.equal(reversed.b.state.doc.toString(), B_CANON, "kept side B is unchanged after reversed left accept")
    assert.equal(reversed.a.state.doc.toString(), "abYYdef\n", "reversed left accept modifies A with B's content")
    reversed.destroy()
    views.pop()

    // ===== Reversing orientation at runtime remaps the buttons =====
    const reorient = new MergeView({base: BASE, a: {doc: A_CANON}, b: {doc: B_CANON}, parent: document.body})
    views.push(reorient)
    assert.equal(
      reorient.dom.querySelector('button[data-conflict-index="0"][data-conflict-accept="left"]').dataset.acceptSide,
      "a", "initial a-b left button keeps A"
    )
    reorient.reconfigure({orientation: "b-a"})
    const runtimeLeft = reorient.dom.querySelector('button[data-conflict-index="0"][data-conflict-accept="left"]')
    assert.equal(runtimeLeft.dataset.acceptSide, "b", "runtime orientation reversal remaps the left button to B")
    click(window, runtimeLeft)
    assert.equal(reorient.a.state.doc.toString(), "abYYdef\n", "runtime-reversed left button resolves against A")
    reorient.destroy()
    views.pop()

    // ===== Without base the classic API shape and copy path remain =====
    const legacy = new MergeView({a: {doc: A_CANON}, b: {doc: B_CANON}, parent: document.body, revertControls: "a-to-b"})
    views.push(legacy)
    assert.equal("conflicts" in legacy, false, "base-less view has no conflicts property")
    assert.equal("conflictsPrecise" in legacy, false, "base-less view has no conflictsPrecise")
    assert.equal("acceptConflict" in legacy, false, "base-less view has no acceptConflict")
    assert.equal("goToConflict" in legacy, false, "base-less view has no goToConflict")
    assert.equal(legacy.chunks.length, 1, "classic two-side chunks still build")
    legacy.updateRevertButtons()
    const chunkButton = legacy.dom.querySelector('[data-chunk="0"]')
    assert.ok(chunkButton, "classic chunk revert button is generated")
    mousedown(window, chunkButton)
    assert.equal(legacy.b.state.doc.toString(), A_CANON, "classic whole-chunk copy still works without base")
    legacy.destroy()
    views.pop()
  } finally {
    for (const v of views) try { v.destroy() } catch { /* already destroyed */ }
    await window.happyDOM.close()
  }
}

/// Precision / scan-budget gating tests.
export async function precision(assert) {
  const window = installDOM()
  let view
  try {
    const N = 200
    const bigBase = ("abcdefghij0123456789").repeat(N)
    const bigA = bigBase.split("").reverse().join("")
    const bigB = bigBase.replace(/a/g, "Q")
    const budget = {scanLimit: 500}

    // Pure projection reports imprecise and refuses to publish groups.
    const analysis = analyzeBaseConflicts(bigBase, bigA, bigB, budget)
    assert.equal(analysis.precise, false, "over-budget diff reports precise=false")
    assert.equal(analysis.conflicts.length, 0, "crude blocks are not published as conflicts")

    // A very tight budget can hit the algorithm's immediate coarse
    // fallback too; that must be flagged as imprecise as well.
    const tight = analyzeBaseConflicts(bigBase, bigA, bigB, {scanLimit: 1})
    assert.equal(tight.precise, false, "tight scan budget with coarse fallback reports precise=false")
    assert.equal(tight.conflicts.length, 0, "tight-budget coarse blocks are not acceptable conflicts")

    // The real MergeView exposes the same gate and disables actions.
    view = new MergeView({
      base: bigBase, a: {doc: bigA}, b: {doc: bigB},
      parent: document.body, diffConfig: budget
    })
    assert.equal(view.conflictsPrecise, false, "MergeView surfaces conflictsPrecise=false")
    assert.equal(view.conflicts.length, 0, "MergeView publishes no crude conflicts")
    assert.equal(view.acceptConflict(0, "a"), false, "accept is disabled when imprecise")
    assert.equal(view.goToConflict(1, "a"), false, "navigation is disabled when imprecise")
    assert.ok(view.dom.querySelector("[data-conflict-warning]"), "an accessible precision warning is shown")
    assert.equal(view.dom.querySelectorAll("button[data-conflict-accept]").length, 0, "no accept buttons for crude analysis")
    const navButtons = view.dom.querySelectorAll("button[data-conflict-nav]")
    assert.ok(navButtons.length >= 2, "navigation buttons are present")
    for (const btn of navButtons) assert.equal(btn.disabled, true, "navigation buttons are disabled")

    // A generous budget on the small canonical example stays precise.
    const fine = analyzeBaseConflicts(BASE, A_CANON, B_CANON, {scanLimit: 5000})
    assert.equal(fine.precise, true, "adequate budget yields precise projection")
    assert.equal(fine.conflicts.length, 1, "canonical conflict is found under adequate budget")

    // An invalid index on a precise view returns false without throwing.
    const small = new MergeView({base: BASE, a: {doc: A_CANON}, b: {doc: B_CANON}, parent: document.body})
    assert.equal(small.acceptConflict(99, "a"), false, "unknown index returns false")
    assert.equal(small.acceptConflict(0, "zz"), false, "unknown side returns false")
    small.destroy()
  } finally {
    view?.destroy()
    await window.happyDOM.close()
  }
}
