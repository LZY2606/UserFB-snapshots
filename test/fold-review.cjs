// Tests for addon/fold/foldreview.js
//
// Loaded by task_support/run-target.cjs through the real CodeMirror bundle
// and a JSDOM document. The three exported groups are:
//   mapping    - record creation rule, coordinate mapping and list contract
//   history    - undo/redo/branch/review/clearHistory lifecycle and steps
//   visibility - fold placeholder badges, nesting, transfer and reveal DOM
//
// Each group receives {CodeMirror, makeEditor, document, window, check}.

"use strict";

const CANONICAL_TEXT = [
  "function outer() {",        // 0
  "  function alpha() {",      // 1
  "    alphaCall();",          // 2
  "  }",                       // 3
  "  function beta() {",        // 4
  "    betaCall();",           // 5
  "  }",                       // 6
  "}",                         // 7
  "tail();"                    // 8
].join("\n");

// Fold ranges that cover each function body (foldCode's actual ranges).
const ALPHA_RANGE = { from: [1, 20], to: [3, 3] };
const BETA_RANGE = { from: [4, 19], to: [6, 3] };
const OUTER_RANGE = { from: [0, 18], to: [7, 1] };

function pos(CM, pair) { return CM.Pos(pair[0], pair[1]); }

function makeCanonical(env, options) {
  const { CodeMirror: CM, makeEditor } = env;
  const cm = makeEditor(CANONICAL_TEXT, Object.assign({ foldReview: true }, options || {}));
  const doc = cm.getDoc();

  function fold(range, force) {
    cm.foldCode(CM.Pos(range.from[0], 0), {
      rangeFinder: () => ({ from: CM.Pos(range.from[0], range.from[1]),
                            to: CM.Pos(range.to[0], range.to[1]) }),
      clearOnEnter: false
    }, force || "fold");
  }

  // Inner folds first, then the outer ancestor, matching real usage.
  fold(ALPHA_RANGE);
  fold(BETA_RANGE);
  fold(OUTER_RANGE);

  const folds = doc.getAllMarks().filter(m => m.__isFold);
  function foldAtLine(line) {
    return folds.find(m => { const f = m.find(); return f && f.from.line === line; });
  }

  return {
    CM, cm, doc,
    P: CM.Pos,
    alpha: foldAtLine(ALPHA_RANGE.from[0]),
    beta: foldAtLine(BETA_RANGE.from[0]),
    outer: foldAtLine(OUTER_RANGE.from[0]),
    fold,
    foldAtLine,
    folds
  };
}

function badgeOf(marker) {
  const node = marker && marker.replacedWith;
  return node && node.nodeType === 1 ? node.querySelector(".CodeMirror-foldreview-count") : null;
}

function badgeText(marker) {
  const badge = badgeOf(marker);
  return badge ? badge.textContent : null;
}

function badgeCountAttr(marker) {
  const badge = badgeOf(marker);
  return badge ? badge.getAttribute("data-count") : null;
}

// ---------------------------------------------------------------------------
// mapping
// ---------------------------------------------------------------------------

async function mapping(env) {
  const { CodeMirror: CM, makeEditor, check } = env;
  const P = CM.Pos;

  // The option exists, defaults to off, and turning it on starts empty.
  check.equal(CM.defaults.foldReview, false, "foldReview default is false");
  const plain = makeEditor("a\nbbb\nc");
  check.equal(plain.options.foldReview, false, "editor default foldReview off");
  check.equal(plain.getFoldChanges().length, 0, "off editor reports no changes");
  check.equal(typeof plain.reviewFoldChange, "function", "reviewFoldChange exposed");
  check.equal(typeof plain.revealFoldChange, "function", "revealFoldChange exposed");

  // --- Canonical scenario: replacement inside one inner function ----------
  const ctx = makeCanonical(env);
  const { cm, doc } = ctx;

  check.equal(cm.getFoldChanges().length, 0, "no records before edits");

  doc.replaceRange("reviewedCall", P(2, 4), P(2, 13), "fold-review-mapping-1");
  let changes = cm.getFoldChanges();
  check.equal(changes.length, 1, "one record for the inner replacement");
  const rec = changes[0];
  check.equal(typeof rec.id, "number", "record id is stable opaque value");
  check.ok(rec.from instanceof CM.Pos && rec.to instanceof CM.Pos,
           "coordinates are CodeMirror.Pos instances");
  check.equal(rec.from.line, 2);
  check.equal(rec.from.ch, 4, "record starts at inserted text start");
  check.equal(rec.to.line, 2);
  check.equal(rec.to.ch, 16, "record covers inserted reviewedCall");

  // The replacement touches both the inner and outer fold geometrically but
  // produces exactly one record (per actual text change).
  check.equal(cm.getFoldChanges().length, 1, "one record per change, not per fold");

  // Returned values are copies: mutating them must not affect state.
  const snapshot = cm.getFoldChanges();
  snapshot[0].from.line = 999;
  snapshot[0].to.ch = 999;
  snapshot.push({ id: 999, from: P(0, 0), to: P(0, 0) });
  const again = cm.getFoldChanges();
  check.equal(again.length, 1, "mutating returned array cannot add records");
  check.equal(again[0].from.line, 2, "internal from unaffected by returned mutation");
  check.equal(again[0].to.ch, 16, "internal to unaffected by returned mutation");

  // Insert two lines before the whole outer function: the insertion point
  // is outside (at/ before the outer fold start boundary), so no new record
  // is born; the existing record moves and keeps its id.
  const oldId = rec.id;
  doc.replaceRange("// header one\n// header two\n", P(0, 0), P(0, 0),
                   "fold-review-mapping-2");
  changes = cm.getFoldChanges();
  check.equal(changes.length, 1, "header insertion creates no record");
  check.equal(changes[0].id, oldId, "record keeps its id while moving");
  check.equal(changes[0].from.line, 4, "record shifted down by two lines");
  check.equal(changes[0].from.ch, 4);
  check.equal(changes[0].to.line, 4);
  check.equal(changes[0].to.ch, 16);
  check.equal(doc.getLine(4), "    reviewedCall();", "edited text moved with lines");

  // Sorting by from, to, creation order.
  const sorted = cm.getFoldChanges();
  check.ok(sorted[0].from.line <= sorted[0].to.line);

  // --- Zero-width anchor from a pure deletion ----------------------------
  const anchorEnv = makeCanonical(env);
  anchorEnv.doc.replaceRange("", P(2, 4), P(2, 9), "fold-review-delete-char");
  // Deleting "alpha" (ch 4..9) inside alpha leaves an anchor at P(2,4).
  let anchorChanges = anchorEnv.cm.getFoldChanges();
  check.equal(anchorChanges.length, 1, "deletion inside fold creates a record");
  check.deepEqual(anchorChanges[0].from, P(2, 4), "pure deletion anchor from");
  check.deepEqual(anchorChanges[0].to, P(2, 4), "pure deletion leaves zero-width anchor");

  // Completely deleting the record's remaining span collapses to the
  // deletion start anchor and yields a second ordered record.
  anchorEnv.doc.replaceRange("", P(2, 0), P(2, 12), "fold-review-delete-line");
  anchorChanges = anchorEnv.cm.getFoldChanges();
  check.equal(anchorChanges.length, 2, "second deletion creates another record");
  check.deepEqual(anchorChanges[0].from, P(2, 0), "earlier anchor mapped to deletion start");
  check.deepEqual(anchorChanges[0].to, P(2, 0));
  check.deepEqual(anchorChanges[1].from, P(2, 0), "new deletion anchor at start");
  check.deepEqual(anchorChanges[1].to, P(2, 0));
  check.ok(anchorChanges[0].id < anchorChanges[1].id, "creation order tie-break by id");

  // --- Boundary touching is not intersection -----------------------------
  const boundary = makeEditor("aaa\nbbb\nccc", { foldReview: true });
  boundary.foldCode(P(1, 0), {
    rangeFinder: () => ({ from: P(1, 0), to: P(1, 3) }),
    clearOnEnter: false
  }, "fold");
  // Insert exactly at the fold's start end point (P(1,0)): boundary only.
  boundary.doc.replaceRange("X", P(1, 0), P(1, 0), "boundary-start-insert");
  check.equal(boundary.getFoldChanges().length, 0,
                  "insertion exactly at fold start boundary creates no record");
  // Insert exactly at the fold's end boundary (end of line 1).
  boundary.doc.replaceRange("Y", P(1, 4), P(1, 4), "boundary-end-insert");
  check.equal(boundary.getFoldChanges().length, 0,
                  "insertion exactly at fold end boundary creates no record");
  // A replacement whose old range only touches the fold end.
  boundary.doc.replaceRange("Z", P(2, 0), P(2, 3), "touch-replace");
  check.equal(boundary.getFoldChanges().length, 0, "range touching fold does not intersect");

  // Insertion strictly inside the fold DOES create a record.
  boundary.doc.replaceRange("Q", P(1, 2), P(1, 2), "inside-insert");
  const inside = boundary.getFoldChanges();
  check.equal(inside.length, 1, "strictly internal insertion creates record");
  check.deepEqual(inside[0].from, P(1, 2), "new record range is inserted text start");
  check.deepEqual(inside[0].to, P(1, 3), "new record covers inserted Q");

  // --- Identical-text replacement creates no record ----------------------
  const same = makeEditor("aaa\nbbb\nccc", { foldReview: true });
  same.foldCode(P(1, 0), {
    rangeFinder: () => ({ from: P(1, 0), to: P(1, 3) }),
    clearOnEnter: false
  }, "fold");
  same.doc.replaceRange("bbb", P(1, 0), P(1, 3), "identical-replace");
  check.equal(same.getFoldChanges().length, 0, "same-text replacement creates no record");

  // --- Range follow-up semantics: boundary insertion absorbed -------------
  const follow = makeEditor("aaa\nbbb\nccc", { foldReview: true });
  follow.foldCode(P(1, 0), {
    rangeFinder: () => ({ from: P(1, 0), to: P(1, 3) }),
    clearOnEnter: false
  }, "fold");
  // Replace "bb" (ch1..3) with "BB": record covers [P(1,1),P(1,3)].
  follow.doc.replaceRange("BB", P(1, 1), P(1, 3), "follow-replace");
  let fr = follow.getFoldChanges()[0];
  check.deepEqual(fr.from, P(1, 1));
  check.deepEqual(fr.to, P(1, 3));
  const followId = fr.id;
  // Insert at the record's start boundary: the insertion is absorbed.
  follow.doc.replaceRange("X", P(1, 1), P(1, 1), "follow-boundary-insert");
  fr = follow.getFoldChanges()[0];
  check.equal(fr.id, followId, "id stable through boundary insertion");
  check.deepEqual(fr.from, P(1, 1), "range start stays at boundary");
  check.deepEqual(fr.to, P(1, 4), "range absorbs inserted char");
  check.equal(follow.doc.getLine(1), "bXBB");

  // Overlapping replacement keeps surviving + replacement content.
  follow.doc.replaceRange("ZZZ", P(1, 0), P(1, 4), "follow-overlap-replace");
  fr = follow.getFoldChanges()[0];
  check.equal(fr.id, followId, "id stable through overlapping replacement");
  check.deepEqual(fr.from, P(1, 0), "overlap maps to replacement start");
  check.deepEqual(fr.to, P(1, 3), "overlap covers replacement text");
  check.equal(follow.doc.getLine(1), "ZZZ");

  // --- Multiple changes in one operation each get a record ---------------
  const multi = makeCanonical(env);
  multi.cm.operation(() => {
    multi.doc.replaceRange("alphaReview", P(2, 4), P(2, 13), "multi-op-a");
    multi.doc.replaceRange("betaReview", P(5, 4), P(5, 12), "multi-op-b");
  });
  const multiChanges = multi.cm.getFoldChanges();
  check.equal(multiChanges.length, 2, "two changes in one op -> two records");
  check.ok(multiChanges[0].from.line < multiChanges[1].from.line,
           "records ordered by position");
  check.equal(multi.doc.getLine(2), "    alphaReview();");
  check.equal(multi.doc.getLine(5), "    betaReview();");

  // Disabled option reports nothing and ignores later edits.
  const toggle = makeCanonical(env, { foldReview: false });
  check.equal(toggle.cm.options.foldReview, false);
  toggle.doc.replaceRange("x", P(2, 4), P(2, 5), "while-disabled");
  check.equal(toggle.cm.getFoldChanges().length, 0, "disabled addon records nothing");
}

// ---------------------------------------------------------------------------
// history
// ---------------------------------------------------------------------------

async function history(env) {
  const { CodeMirror: CM, check } = env;
  const P = CM.Pos;

  // --- Canonical undo/redo: same ids, ranges restored, step counts -------
  const ctx = makeCanonical(env);
  const { cm, doc } = ctx;

  doc.replaceRange("reviewedCall", P(2, 4), P(2, 13), "hist-h1");
  const id = cm.getFoldChanges()[0].id;
  check.equal(cm.historySize().undo, 1, "one text history step after H1");

  doc.replaceRange("// header one\n// header two\n", P(0, 0), P(0, 0), "hist-h2");
  check.equal(cm.historySize().undo, 2, "second distinct edit is another step");
  check.equal(cm.getFoldChanges()[0].id, id, "id survives mapping edit");
  check.equal(cm.getFoldChanges()[0].from.line, 4);

  // Undo the header insertion: record range moves back, id unchanged and
  // record still current (the undone step created no record).
  doc.undo();
  check.equal(cm.historySize().undo, 1);
  check.equal(cm.historySize().redo, 1);
  let changes = cm.getFoldChanges();
  check.equal(changes.length, 1, "earlier record survives undo of later edit");
  check.equal(changes[0].id, id, "same id after undo of unrelated step");
  check.deepEqual(changes[0].from, P(2, 4), "range restored by undo mapping");
  check.deepEqual(changes[0].to, P(2, 16));
  check.equal(doc.getLine(2), "    reviewedCall();");

  // Undo the creating edit: its record is deactivated.
  doc.undo();
  check.equal(cm.historySize().undo, 0);
  check.equal(cm.historySize().redo, 2);
  check.equal(cm.getFoldChanges().length, 0, "creating step undone -> record hidden");
  check.equal(cm.reviewFoldChange(id), false, "cannot review an undone record");
  cm.setCursor(P(0, 0));
  check.equal(cm.revealFoldChange(id), false, "cannot reveal an undone record");
  check.deepEqual(cm.getCursor(), P(0, 0), "failed reveal does not move cursor");
  check.equal(doc.getValue(), CANONICAL_TEXT, "text fully restored by undo");

  // Redo restores the original id and the post-edit range.
  doc.redo();
  check.equal(cm.historySize().undo, 1);
  check.equal(cm.historySize().redo, 1);
  changes = cm.getFoldChanges();
  check.equal(changes.length, 1, "redo brings record back");
  check.equal(changes[0].id, id, "redo restores original id");
  check.deepEqual(changes[0].from, P(2, 4));
  check.deepEqual(changes[0].to, P(2, 16));
  check.equal(doc.getLine(2), "    reviewedCall();");

  doc.redo();
  check.equal(cm.historySize().undo, 2);
  check.equal(cm.historySize().redo, 0);
  changes = cm.getFoldChanges();
  check.equal(changes[0].id, id, "id stable through full redo");
  check.equal(changes[0].from.line, 4);
  check.equal(doc.getLine(4), "    reviewedCall();");

  // --- Edits merged into one native step travel together -----------------
  const merged = makeCanonical(env);
  const m0 = merged.cm.historySize().undo;
  merged.cm.operation(() => {
    merged.doc.replaceRange("alphaReview", P(2, 4), P(2, 9), "merge-step");
    merged.doc.replaceRange("betaReview", P(5, 4), P(5, 12), "merge-step");
  });
  check.equal(merged.cm.historySize().undo, m0 + 1,
              "two edits in one operation merge into one native step");
  const mergedIds = merged.cm.getFoldChanges().map(c => c.id).sort();
  check.equal(mergedIds.length, 2, "both records exist before undo");
  merged.doc.undo();
  check.equal(merged.cm.getFoldChanges().length, 0,
                  "one undo removes the whole merged step and both records");
  check.equal(merged.doc.getLine(2), "    alphaCall();");
  check.equal(merged.doc.getLine(5), "    betaCall();");
  merged.doc.redo();
  const redoneIds = merged.cm.getFoldChanges().map(c => c.id).sort();
  check.deepEqual(redoneIds, mergedIds, "redo restores both original ids");

  // --- New branch after undo discards old redo records -------------------
  const branch = makeCanonical(env);
  branch.doc.replaceRange("branchEdit", P(2, 4), P(2, 9), "branch-h1");
  const branchId = branch.cm.getFoldChanges()[0].id;
  branch.doc.undo();
  check.equal(branch.cm.getFoldChanges().length, 0);
  // A new edit outside every fold starts a fresh branch and clears redo.
  branch.doc.replaceRange("tail2", P(8, 0), P(8, 4), "branch-new");
  check.equal(branch.cm.historySize().redo, 0, "new branch clears native redo stack");
  check.equal(branch.cm.getFoldChanges().length, 0, "discarded redo records stay gone");
  check.equal(branch.cm.reviewFoldChange(branchId), false, "discarded id unknown");
  check.equal(branch.cm.revealFoldChange(branchId), false, "discarded id cannot reveal");
  branch.doc.redo(); // Nothing to redo.
  check.equal(branch.doc.getLine(8), "tail2();", "redo is a no-op after branch");

  // --- Reviewed ids never reappear across undo/redo ----------------------
  const reviewed = makeCanonical(env);
  reviewed.doc.replaceRange("reviewedOnce", P(2, 4), P(2, 9), "review-h1");
  const rvId = reviewed.cm.getFoldChanges()[0].id;
  check.equal(reviewed.cm.reviewFoldChange(rvId), true, "review handles current record");
  check.equal(reviewed.cm.reviewFoldChange(rvId), false, "double review returns false");
  check.equal(reviewed.cm.getFoldChanges().length, 0, "reviewed record leaves list");
  reviewed.doc.undo();
  check.equal(reviewed.cm.getFoldChanges().length, 0, "reviewed id absent after undo");
  check.equal(reviewed.cm.revealFoldChange(rvId), false, "reviewed id reveal false");
  reviewed.doc.redo();
  check.equal(reviewed.cm.getFoldChanges().length, 0, "reviewed id stays absent after redo");
  check.equal(reviewed.cm.reviewFoldChange(rvId), false, "reviewed id never current again");

  // --- Review / fold / unfold / reveal do not add text undo steps --------
  const steps = makeCanonical(env);
  steps.doc.replaceRange("stepEdit", P(2, 4), P(2, 9), "steps-h1");
  const undoCount = steps.cm.historySize().undo;
  const stepId = steps.cm.getFoldChanges()[0].id;
  steps.alpha.clear(); // unfold (marker clear)
  steps.cm.foldCode(P(1, 0), {
    rangeFinder: () => ({ from: P(1, 20), to: P(3, 3) }),
    clearOnEnter: false
  }, "fold"); // fold again
  check.equal(steps.cm.historySize().undo, undoCount,
              "fold/unfold add no text history steps");
  // reveal expands folds and moves the selection; still no text step.
  check.equal(steps.cm.revealFoldChange(stepId), true, "reveal current unreviewed record");
  check.equal(steps.cm.historySize().undo, undoCount,
              "reveal adds no text history step");
  check.equal(steps.cm.reviewFoldChange(stepId), true, "review still works after reveal");
  check.equal(steps.cm.historySize().undo, undoCount,
              "review adds no text history step");
  steps.doc.undo();
  check.equal(steps.doc.getLine(2), "    alphaCall();",
              "one undo still reverts only the text edit");

  // --- clearHistory wipes review records --------------------------------
  const cleared = makeCanonical(env);
  cleared.doc.replaceRange("clearMe", P(2, 4), P(2, 9), "clear-h1");
  const clearId = cleared.cm.getFoldChanges()[0].id;
  cleared.cm.clearHistory();
  check.equal(cleared.cm.getFoldChanges().length, 0, "clearHistory clears records");
  check.equal(cleared.cm.reviewFoldChange(clearId), false, "old id invalid after clearHistory");
  cleared.doc.replaceRange("afterClear", P(2, 4), P(2, 9), "clear-h2");
  const newAfterClear = cleared.cm.getFoldChanges();
  check.equal(newAfterClear.length, 1, "records work again after clearHistory");
  check.equal(cleared.cm.historySize().undo, 1, "new history starts fresh");

  // --- Disabling clears state/listeners; re-enabling starts empty --------
  const toggle = makeCanonical(env);
  toggle.doc.replaceRange("beforeOff", P(2, 4), P(2, 9), "toggle-h1");
  check.equal(toggle.cm.getFoldChanges().length, 1);
  toggle.cm.setOption("foldReview", false);
  check.equal(toggle.cm.getFoldChanges().length, 0, "disable clears records");
  toggle.doc.replaceRange("whileOff", P(2, 4), P(2, 9), "toggle-off-edit");
  check.equal(toggle.cm.getFoldChanges().length, 0, "listeners removed while disabled");
  toggle.cm.setOption("foldReview", true);
  check.equal(toggle.cm.getFoldChanges().length, 0, "re-enable starts from empty");
  toggle.doc.replaceRange("afterOn", P(2, 4), P(2, 9), "toggle-on-edit");
  const after = toggle.cm.getFoldChanges();
  check.equal(after.length, 1, "new records after re-enable");
  check.equal(after[0].id, 1, "id sequence restarts from empty");
}

// ---------------------------------------------------------------------------
// visibility
// ---------------------------------------------------------------------------

async function visibility(env) {
  const { CodeMirror: CM, makeEditor, document, check } = env;
  const P = CM.Pos;
  const settle = (ms) => new Promise(resolve => setTimeout(resolve, ms || 20));

  // --- Nested folds: only the outer placeholder shows the count ----------
  const ctx = makeCanonical(env);
  const { cm, doc, alpha, beta, outer } = ctx;
  const wrapper = cm.getWrapperElement();

  // Before any edit there are no badges anywhere.
  check.equal(wrapper.querySelectorAll(".CodeMirror-foldreview-count").length, 0,
              "no badges with zero records");

  doc.replaceRange("reviewedCall", P(2, 4), P(2, 13), "vis-h1");

  // Outer fold is the only rendered placeholder while it hides the inners.
  const renderedMarkers = wrapper.querySelectorAll(".CodeMirror-foldmarker");
  check.equal(renderedMarkers.length, 1, "only outer fold marker rendered");
  check.ok(renderedMarkers[0].querySelector(".CodeMirror-foldreview-count"),
           "outer placeholder contains count badge");
  const outerBadge = renderedMarkers[0].querySelector(".CodeMirror-foldreview-count");
  check.equal(outerBadge.textContent, "1", "outer badge text is unreviewed count");
  check.equal(outerBadge.getAttribute("data-count"), "1",
              "outer badge data-count matches");
  check.equal(badgeText(outer), "1", "outer marker handle badge text");
  check.equal(badgeCountAttr(outer), "1", "outer marker handle data-count");
  check.equal(badgeOf(alpha), null, "inner alpha badge not attached while outer covers it");
  check.equal(badgeOf(beta), null, "inner beta badge absent");

  // The list still carries the record with its coordinates.
  const changes = cm.getFoldChanges();
  check.equal(changes.length, 1);
  const id = changes[0].id;

  // The badge span lives inside foldCode's actual placeholder element.
  check.equal(outerBadge.parentNode, outer.replacedWith,
              "badge is a child of the fold placeholder");
  check.ok(outer.replacedWith.className.indexOf("CodeMirror-foldmarker") >= 0,
           "marker handle is the CodeMirror fold placeholder");

  // --- Outside insertion keeps the outer count at one (mapping combo) ----
  const shifted = makeCanonical(env);
  shifted.doc.replaceRange("reviewedCall", P(2, 4), P(2, 13), "vis-h2a");
  const shiftedId = shifted.cm.getFoldChanges()[0].id;
  check.equal(badgeText(shifted.outer), "1", "outer count 1 before header insert");
  shifted.doc.replaceRange("// header one\n// header two\n", P(0, 0), P(0, 0), "vis-h2b");
  check.equal(badgeText(shifted.outer), "1", "outer count stays 1 after outside insertion");
  check.equal(badgeCountAttr(shifted.outer), "1", "outer data-count still 1");
  check.equal(shifted.cm.getFoldChanges()[0].id, shiftedId, "record keeps its id");
  check.equal(shifted.cm.getFoldChanges()[0].from.line, 4, "record moved with insertion");

  // --- Expand the outer fold: count transfers to the changed inner -------
  // JSDOM has no layout engine, so CM only builds part of the render tree;
  // the persistent placeholder nodes on the fold marks are the stable DOM
  // handles and are exactly the elements foldCode created.
  ctx.outer.clear();
  await settle(20);
  cm.refresh();
  await settle(20);

  check.equal(doc.getAllMarks().filter(m => m.__isFold).length, 2,
              "outer fold removed, two inner folds remain");
  check.equal(badgeText(ctx.alpha), "1", "changed inner alpha shows count");
  check.equal(badgeCountAttr(ctx.alpha), "1", "alpha data-count matches");
  const alphaBadge = badgeOf(ctx.alpha);
  check.ok(alphaBadge && alphaBadge.className === "CodeMirror-foldreview-count",
           "alpha placeholder contains the count span");
  check.equal(alphaBadge.parentNode, ctx.alpha.replacedWith,
              "alpha badge inside alpha placeholder");
  check.equal(badgeOf(ctx.beta), null, "unrelated inner beta has no badge");
  check.ok(wrapper.querySelector(".CodeMirror-foldreview-count"),
           "at least one badge present in the editor DOM");
  // The record remains in the review list even though it is now hidden by
  // alpha only.
  check.equal(cm.getFoldChanges().length, 1, "record still listed under inner fold");

  // --- Reveal only the covering inner fold, never the sibling ------------
  const cursorBefore = cm.getCursor();
  check.equal(cm.revealFoldChange(id), true, "reveal returns true for current record");
  await settle(20);
  check.ok(!cm.isFolded(P(2, 4)), "change location unfolded");
  check.equal(cm.isFolded(P(5, 4)), true, "sibling beta stays folded");
  check.ok(alpha.explicitlyCleared, "covering alpha fold cleared");
  check.ok(!beta.explicitlyCleared, "sibling beta marker not cleared");
  check.ok(beta.replacedWith.className.indexOf("CodeMirror-foldmarker") >= 0,
           "sibling placeholder remains a fold marker");
  check.equal(badgeOf(beta), null, "sibling has no count badge");
  check.equal(badgeOf(alpha), null, "cleared alpha keeps no badge");
  // Range selected: the replaced text is selected and cursor at range end.
  check.equal(cm.getSelection(), "reviewedCall", "record range selected");
  const cursor = cm.getCursor();
  check.equal(cursor.line, 2, "cursor on record line");
  check.equal(cursor.ch, 16, "cursor at record range end");
  check.notEqual(cursor.line, cursorBefore.line, "cursor actually moved");
  // Reveal must not mark the record reviewed.
  check.equal(cm.getFoldChanges().length, 1, "reveal does not auto-review");
  check.equal(wrapper.querySelectorAll(".CodeMirror-foldreview-count").length, 0,
              "no stale badge after the covering fold is opened");

  // Reveal of a reviewed id is false and moves nothing.
  check.equal(cm.reviewFoldChange(id), true);
  const cursorAfterReview = cm.getCursor();
  check.equal(cm.revealFoldChange(id), false, "reviewed id cannot reveal");
  check.deepEqual(cm.getCursor(), cursorAfterReview, "reviewed reveal does not move cursor");
  check.equal(cm.revealFoldChange(999999), false, "unknown id reveal false");

  // --- Zero-width anchor counts while strictly inside a fold --------------
  const zero = makeEditor("function z() {\n  call();\n}\n", { foldReview: true });
  const zdoc = zero.doc;
  zero.foldCode(P(0, 0), {
    rangeFinder: () => ({ from: P(0, 12), to: P(2, 1) }),
    clearOnEnter: false
  }, "fold");
  const zFold = zdoc.getAllMarks().filter(m => m.__isFold)[0];
  // Delete "call" leaving an anchor at P(1, 2).
  zdoc.replaceRange("", P(1, 2), P(1, 6), "zero-anchor-delete");
  const zChanges = zero.getFoldChanges();
  check.equal(zChanges.length, 1);
  check.deepEqual(zChanges[0].from, P(1, 2));
  check.deepEqual(zChanges[0].to, P(1, 2));
  const zBadge = badgeOf(zFold);
  check.ok(zBadge, "zero-width record gets a badge inside its fold placeholder");
  check.equal(zBadge.textContent, "1");
  check.equal(zBadge.getAttribute("data-count"), "1");
  check.ok(zero.getWrapperElement().querySelector(".CodeMirror-foldreview-count"),
           "zero-width badge present in editor DOM");

  // --- Fold invalidation by edits leaves no stale badge ------------------
  const stale = makeEditor("function s() {\n  body();\n}\n", { foldReview: true });
  stale.foldCode(P(0, 0), {
    rangeFinder: () => ({ from: P(0, 12), to: P(2, 1) }),
    clearOnEnter: false
  }, "fold");
  const staleFold = stale.doc.getAllMarks().filter(m => m.__isFold)[0];
  stale.doc.replaceRange("x", P(1, 2), P(1, 6), "stale-edit");
  check.equal(badgeText(staleFold), "1", "badge shows before invalidating edit");
  // Delete the whole folded body region; the fold mark is stretched away.
  stale.doc.replaceRange("", P(0, 12), P(2, 1), "stale-invalidate");
  await settle(20);
  check.equal(stale.doc.getAllMarks().filter(m => m.__isFold).length, 0,
              "fold mark gone after invalidating edit");
  check.equal(stale.getWrapperElement().querySelectorAll(".CodeMirror-foldreview-count").length,
              0, "no stale badge after fold invalidated by edit");

  // --- Manual re-fold after expansion restores the badge -----------------
  const refold = makeCanonical(env);
  refold.doc.replaceRange("refoldEdit", P(2, 4), P(2, 9), "refold-h1");
  const rfId = refold.cm.getFoldChanges()[0].id;
  // Open every fold.
  refold.alpha.clear();
  refold.beta.clear();
  refold.outer.clear();
  await settle(20);
  check.equal(refold.doc.getAllMarks().filter(m => m.__isFold).length, 0,
              "all folds cleared");
  check.equal(refold.cm.getFoldChanges().length, 1, "record visible in list while unfolded");
  check.equal(refold.cm.getWrapperElement().querySelectorAll(".CodeMirror-foldreview-count").length,
              0, "no badges while all folds are open");
  // Manually fold only alpha again.
  refold.cm.foldCode(P(1, 0), {
    rangeFinder: () => ({ from: P(1, 20), to: P(3, 3) }),
    clearOnEnter: false
  }, "fold");
  const newAlpha = refold.doc.getAllMarks().filter(m => m.__isFold)
    .find(m => { const f = m.find(); return f && f.from.line === 1; });
  check.ok(newAlpha, "alpha re-folded");
  check.equal(badgeText(newAlpha), "1", "manual fold shows existing record count");
  check.equal(refold.cm.getFoldChanges()[0].id, rfId, "record id unchanged across fold toggles");

  // --- Disabling removes badges and listeners -----------------------------
  const off = makeCanonical(env);
  off.doc.replaceRange("offEdit", P(2, 4), P(2, 9), "vis-off-h1");
  check.ok(off.cm.getWrapperElement().querySelector(".CodeMirror-foldreview-count"));
  off.cm.setOption("foldReview", false);
  check.equal(off.cm.getWrapperElement().querySelectorAll(".CodeMirror-foldreview-count").length,
              0, "disable removes all badges");
  off.doc.replaceRange("later", P(2, 4), P(2, 9), "vis-off-edit");
  check.equal(off.cm.getWrapperElement().querySelectorAll(".CodeMirror-foldreview-count").length,
              0, "no badges after disable and further edits");

  // The injected document is the same JSDOM document the editor uses.
  check.ok(document.body.contains(wrapper), "editor wrapper attached to provided document");
}

module.exports = { mapping, history, visibility };
