// CodeMirror fold review addon
// Copyright (c) 2026 and others
// Distributed under an MIT license: https://codemirror.net/5/LICENSE

// Adds an opt-in "foldReview" mode that records text changes hidden by
// folded code, tracks those records through later edits and undo/redo,
// renders unreviewed counts inside the fold placeholders, and can reveal
// a recorded change by unfolding exactly the folds covering it.
//
// The addon only listens to editor events and keeps its own bookkeeping.
// It never creates text changes, so the native history grouping and the
// number of text undo steps are untouched.

(function(mod) {
  if (typeof exports == "object" && typeof module == "object") // CommonJS
    mod(require("../../lib/codemirror"));
  else if (typeof define == "function" && define.amd) // AMD
    define(["../../lib/codemirror"], mod);
  else // Plain browser env
    mod(CodeMirror);
})(function(CodeMirror) {
  "use strict";

  var Pos = CodeMirror.Pos;
  var cmp = CodeMirror.cmpPos;

  var OPTION_NAME = "foldReview";
  var BADGE_CLASS = "CodeMirror-foldreview-count";
  var PATCH_FLAG = "__foldReviewClearPatched";
  var DOC_PATCH_FLAG = "__foldReviewDocClearPatched";

  // ------------------------------------------------------------------
  // Small position / range helpers
  // ------------------------------------------------------------------

  function copyPos(p) { return Pos(p.line, p.ch); }

  // Post-change position of the end of the inserted text of a change.
  // Mirrors CodeMirror's internal changeEnd helper.
  function changeEndPos(ch) {
    var text = ch.text || [""];
    var last = text[text.length - 1] || "";
    return Pos(ch.from.line + text.length - 1,
                last.length + (text.length === 1 ? ch.from.ch : 0));
  }

  function sameTextLines(a, b) {
    if (!a || !b || a.length !== b.length) return false;
    for (var i = 0; i < a.length; ++i)
      if (a[i] !== b[i]) return false;
    return true;
  }

  // Strict overlap of two half-open Pos intervals. Intervals that only
  // touch at an endpoint (a.to == b.from or a.from == b.to) do not
  // intersect.
  function intervalsOverlap(aFrom, aTo, bFrom, bTo) {
    return cmp(aFrom, bTo) < 0 && cmp(bFrom, aTo) < 0;
  }

  function posStrictlyInside(p, range) {
    return cmp(range.from, p) < 0 && cmp(p, range.to) < 0;
  }

  // A review record covers a fold when its range overlaps the fold's
  // actual range, or (for a zero-width anchor) when the anchor is strictly
  // inside the fold.
  function recordHitsFold(record, fold) {
    if (cmp(record.from, record.to) === 0)
      return posStrictlyInside(record.from, fold);
    return intervalsOverlap(record.from, record.to, fold.from, fold.to);
  }

  // Live fold marks, using the ranges CodeMirror itself maintains for the
  // foldCode marks (their find() results already follow every edit).
  function snapshotFolds(cm) {
    var marks = cm.getAllMarks();
    var folds = [];
    for (var i = 0; i < marks.length; ++i) {
      var mark = marks[i];
      if (!mark.__isFold) continue;
      var range = mark.find();
      if (range && range.from && range.to)
        folds.push({marker: mark, from: copyPos(range.from), to: copyPos(range.to)});
    }
    return folds;
  }

  function topChangeEvent(historyArray) {
    for (var i = historyArray.length - 1; i >= 0; --i)
      if (!historyArray[i].ranges) return historyArray[i];
    return null;
  }

  // ------------------------------------------------------------------
  // Range mapping
  //
  // Records behave like ranges that keep covering the changed content:
  // edits outside translate the endpoints; insertions inside or at the
  // boundaries are absorbed; overlapping replacements keep the surviving
  // content together with the newly inserted text; a record whose whole
  // span is deleted collapses to a zero-width anchor at the deletion
  // start.
  // ------------------------------------------------------------------

  function mapRecordRange(record, ch) {
    var f = ch.from, t = ch.to;
    var text = ch.text || [""];
    var e = changeEndPos(ch);
    var isInsertion = cmp(f, t) === 0;
    var a = record.from, b = record.to;
    var pieces = [];

    // Map a position that lies at or after the old change end into the
    // post-change document.
    function mapAfter(p) {
      if (cmp(p, t) === 0) return copyPos(e);
      var lineShift = text.length - 1 - (t.line - f.line);
      var chOut = p.ch;
      if (p.line === t.line) chOut += e.ch - t.ch;
      return Pos(p.line + lineShift, chOut);
    }

    // Surviving part of the record strictly before the old change start.
    if (cmp(a, f) < 0) {
      var leftEnd = cmp(b, f) < 0 ? copyPos(b) : copyPos(f);
      pieces.push({from: copyPos(a), to: leftEnd});
    }

    // Surviving part of the record strictly after the old change end.
    if (cmp(b, t) > 0) {
      var rightStart = cmp(a, t) > 0 ? mapAfter(copyPos(a)) : copyPos(e);
      pieces.push({from: rightStart, to: mapAfter(copyPos(b))});
    }

    // The replacement's new text stays covered when the old ranges
    // overlap, or when a pure insertion lands inside the record or on
    // either of its boundaries.
    var overlaps = cmp(a, t) < 0 && cmp(f, b) < 0;
    var insertionAtBoundary = isInsertion &&
      cmp(a, f) <= 0 && cmp(f, b) <= 0;
    if (overlaps || insertionAtBoundary)
      pieces.push({from: copyPos(f), to: copyPos(e)});

    if (!pieces.length) {
      // Nothing overlaps (or the intervals only touch): plain coordinate
      // translation.
      if (cmp(b, f) <= 0)
        return {from: copyPos(a), to: copyPos(b)};
      return {from: mapAfter(copyPos(a)), to: mapAfter(copyPos(b))};
    }

    var outFrom = pieces[0].from, outTo = pieces[0].to;
    for (var i = 1; i < pieces.length; ++i) {
      if (cmp(pieces[i].from, outFrom) < 0) outFrom = pieces[i].from;
      if (cmp(pieces[i].to, outTo) > 0) outTo = pieces[i].to;
    }
    return {from: outFrom, to: outTo};
  }

  // ------------------------------------------------------------------
  // Per-editor controller
  // ------------------------------------------------------------------

  function ReviewController(cm) {
    this.cm = cm;
    this.records = [];          // All records in creation order.
    this.byId = new Map();      // id -> record
    this.idSeq = 0;
    this.seqSeq = 0;
    // Parallel stacks mirroring the native history's change events.
    // Each group collects the record ids born in that native step.
    this.doneGroups = [];
    this.undoGroups = [];
    this.batchFolds = null;     // Fold ranges snapshot for the current op.
    this.enabled = true;

    this.onBeforeChange = this.handleBeforeChange.bind(this);
    this.onChanges = this.handleChanges.bind(this);
    this.onFoldActivity = this.refresh.bind(this);

    cm.on("beforeChange", this.onBeforeChange);
    cm.on("changes", this.onChanges);
    cm.on("fold", this.onFoldActivity);
    cm.on("unfold", this.onFoldActivity);
    cm.on("markerCleared", this.onFoldActivity);

    this.syncHistoryStacks();
  }

  ReviewController.prototype.syncHistoryStacks = function() {
    var history = this.cm.doc.history;
    this.doneGroups = [];
    this.undoGroups = [];
    var self = this;
    function mirror(array, stack) {
      for (var i = 0; i < array.length; ++i) {
        var event = array[i];
        if (event.ranges) continue; // Selection-only event.
        var group = {ids: []};
        event.__foldReviewGroup = group;
        stack.push(group);
      }
    }
    mirror(history.done, this.doneGroups);
    mirror(history.undone, this.undoGroups);
  };

  ReviewController.prototype.resetRecords = function() {
    this.records = [];
    this.byId = new Map();
    this.idSeq = 0;
    this.seqSeq = 0;
    this.batchFolds = null;
    this.syncHistoryStacks();
    this.refresh();
  };

  ReviewController.prototype.destroy = function() {
    var cm = this.cm;
    cm.off("beforeChange", this.onBeforeChange);
    cm.off("changes", this.onChanges);
    cm.off("fold", this.onFoldActivity);
    cm.off("unfold", this.onFoldActivity);
    cm.off("markerCleared", this.onFoldActivity);
    this.removeBadges();
    this.enabled = false;
  };

  // Capture the fold geometry just before the first change of an
  // operation is applied. Every change in the batch is judged against
  // these ranges, which are the actual foldCode ranges at edit time.
  ReviewController.prototype.handleBeforeChange = function() {
    if (!this.batchFolds)
      this.batchFolds = snapshotFolds(this.cm);
  };

  ReviewController.prototype.handleChanges = function(cm, changeObjs) {
    var preFolds = this.batchFolds;
    this.batchFolds = null;
    if (!preFolds) preFolds = snapshotFolds(cm);

    var batchNew = [];
    var sawUndo = false, sawRedo = false;

    for (var i = 0; i < changeObjs.length; ++i) {
      var ch = changeObjs[i];
      if (ch.origin === "undo") sawUndo = true;
      else if (ch.origin === "redo") sawRedo = true;

      var identical = sameTextLines(ch.removed, ch.text);

      // Follow every existing record through the applied change, including
      // undo/redo traversals, so ranges restore and re-map identically.
      if (!identical) {
        for (var j = 0; j < this.records.length; ++j) {
          var mapped = mapRecordRange(this.records[j], ch);
          this.records[j].from = mapped.from;
          this.records[j].to = mapped.to;
        }
      }

      // Undo/redo never mint records, and a text-preserving replacement
      // (old and new text identical) does not produce one either.
      if (ch.origin !== "undo" && ch.origin !== "redo" && !identical &&
          this.changeHitsFold(ch, preFolds)) {
        var record = {
          id: ++this.idSeq,
          seq: ++this.seqSeq,
          from: copyPos(ch.from),
          to: changeEndPos(ch),
          active: true,
          reviewed: false,
          group: null
        };
        this.records.push(record);
        this.byId.set(record.id, record);
        batchNew.push(record);
      }
    }

    this.reconcileHistory(sawUndo, sawRedo, batchNew);
    this.refresh();
  };

  ReviewController.prototype.changeHitsFold = function(ch, folds) {
    var insertion = cmp(ch.from, ch.to) === 0;
    for (var i = 0; i < folds.length; ++i) {
      var f = folds[i];
      if (insertion) {
        // An insertion point must be strictly inside the fold; a point
        // exactly on either end is just touching.
        if (posStrictlyInside(ch.from, f)) return true;
      } else if (intervalsOverlap(ch.from, ch.to, f.from, f.to)) {
        return true;
      }
    }
    return false;
  };

  // Keep record activation in lock-step with the native history steps.
  ReviewController.prototype.reconcileHistory = function(sawUndo, sawRedo, batchNew) {
    var history = this.cm.doc.history;

    if (sawUndo && !sawRedo) {
      // One native change event was moved done -> undone.
      var undoneGroup = this.doneGroups.pop() || {ids: []};
      this.deactivateGroup(undoneGroup);
      this.undoGroups.push(undoneGroup);
      var undoneEvent = topChangeEvent(history.undone);
      if (undoneEvent) undoneEvent.__foldReviewGroup = undoneGroup;
      return;
    }

    if (sawRedo && !sawUndo) {
      var redoneGroup = this.undoGroups.pop() || {ids: []};
      this.activateGroup(redoneGroup);
      this.doneGroups.push(redoneGroup);
      var doneEvent = topChangeEvent(history.done);
      if (doneEvent) doneEvent.__foldReviewGroup = redoneGroup;
      return;
    }

    // A new forward edit after an undo starts a fresh branch: CodeMirror
    // clears hist.undone, so the records of the discarded redo branch are
    // dropped as well.
    if (this.undoGroups.length)
      this.discardUndoBranch();

    // Attach the records born in this batch to the native step that
    // received the changes (either the top event, possibly merged with
    // an earlier operation, or a freshly pushed event).
    var topEvent = topChangeEvent(history.done);
    var group = topEvent && topEvent.__foldReviewGroup;
    if (!group) {
      group = {ids: []};
      if (topEvent) topEvent.__foldReviewGroup = group;
      this.doneGroups.push(group);
    }
    for (var i = 0; i < batchNew.length; ++i) {
      batchNew[i].group = group;
      group.ids.push(batchNew[i].id);
    }
  };

  ReviewController.prototype.deactivateGroup = function(group) {
    var self = this;
    group.ids.forEach(function(id) {
      var record = self.byId.get(id);
      if (record) record.active = false;
    });
  };

  ReviewController.prototype.activateGroup = function(group) {
    var self = this;
    group.ids.forEach(function(id) {
      var record = self.byId.get(id);
      if (record) record.active = true;
    });
  };

  ReviewController.prototype.discardUndoBranch = function() {
    while (this.undoGroups.length) {
      var group = this.undoGroups.pop();
      var self = this;
      group.ids.forEach(function(id) {
        var record = self.byId.get(id);
        if (!record) return;
        self.byId.delete(id);
        var index = self.records.indexOf(record);
        if (index >= 0) self.records.splice(index, 1);
      });
    }
  };

  ReviewController.prototype.currentChanges = function() {
    var self = this;
    var visible = this.records.filter(function(r) {
      return r.active && !r.reviewed;
    });
    visible.sort(function(x, y) {
      var c = cmp(x.from, y.from);
      if (c) return c;
      c = cmp(x.to, y.to);
      if (c) return c;
      return x.seq - y.seq;
    });
    return visible.map(function(r) {
      // Fresh Pos instances and plain objects: mutating the returned
      // value can never touch internal state.
      return {id: r.id, from: copyPos(r.from), to: copyPos(r.to)};
    });
  };

  ReviewController.prototype.review = function(id) {
    var record = this.byId.get(id);
    if (!record || !record.active || record.reviewed) return false;
    record.reviewed = true;
    this.refresh();
    return true;
  };

  ReviewController.prototype.reveal = function(id) {
    var cm = this.cm;
    var record = this.byId.get(id);
    if (!record || !record.active || record.reviewed) return false;

    var folds = snapshotFolds(cm);
    var targets = [];
    for (var i = 0; i < folds.length; ++i)
      if (recordHitsFold(record, folds[i])) targets.push(folds[i]);

    // Ancestors first so outer placeholders disappear before inner ones.
    targets.sort(function(x, y) {
      var c = cmp(x.from, y.from);
      if (c) return c;
      return cmp(y.to, x.to);
    });
    for (var k = 0; k < targets.length; ++k) {
      var marker = targets[k].marker;
      if (!marker.explicitlyCleared) marker.clear();
    }

    if (cmp(record.from, record.to) < 0)
      cm.setSelection(copyPos(record.from), copyPos(record.to));
    else
      cm.setCursor(copyPos(record.from));
    cm.scrollIntoView({from: copyPos(record.from), to: copyPos(record.to)});

    this.refresh();
    return true;
  };

  // ------------------------------------------------------------------
  // Badge rendering
  // ------------------------------------------------------------------

  function placeholderNode(marker) {
    var replaced = marker.replacedWith;
    if (replaced && replaced.nodeType === 1) return replaced;
    var widgetNode = marker.widgetNode;
    if (widgetNode && widgetNode.nodeType === 1) {
      var inner = widgetNode.querySelector(".CodeMirror-foldmarker");
      return inner || widgetNode;
    }
    return null;
  }

  function removeBadge(node) {
    if (!node) return;
    var badges = node.querySelectorAll("." + BADGE_CLASS);
    for (var i = badges.length - 1; i >= 0; --i) {
      var badge = badges[i];
      if (badge.parentNode) badge.parentNode.removeChild(badge);
    }
  }

  ReviewController.prototype.removeBadges = function() {
    var folds = snapshotFolds(this.cm);
    for (var i = 0; i < folds.length; ++i)
      removeBadge(placeholderNode(folds[i].marker));
    var wrapper = this.cm.getWrapperElement && this.cm.getWrapperElement();
    if (wrapper) {
      var leftovers = wrapper.querySelectorAll("." + BADGE_CLASS);
      for (var j = leftovers.length - 1; j >= 0; --j) {
        if (leftovers[j].parentNode) leftovers[j].parentNode.removeChild(leftovers[j]);
      }
    }
  };

  ReviewController.prototype.refresh = function() {
    if (!this.enabled) return;
    var folds = snapshotFolds(this.cm);
    var counts = new Map();
    var livePlaceholders = new Set();

    for (var fi = 0; fi < folds.length; ++fi) {
      var placeholder = placeholderNode(folds[fi].marker);
      if (placeholder) livePlaceholders.add(placeholder);
    }

    var visible = this.records.filter(function(r) {
      return r.active && !r.reviewed;
    });

    for (var i = 0; i < visible.length; ++i) {
      var record = visible[i];
      var owner = null;
      for (var j = 0; j < folds.length; ++j) {
        var fold = folds[j];
        if (!recordHitsFold(record, fold)) continue;
        // Folds are either disjoint or nested (collapsed markers cannot
        // partially overlap); assign the record to the outermost covering
        // fold, whose placeholder is the one actually visible.
        if (!owner || isOuterFold(fold, owner)) owner = fold;
      }
      if (owner) counts.set(owner.marker, (counts.get(owner.marker) || 0) + 1);
    }

    for (var k = 0; k < folds.length; ++k)
      updateFoldBadge(folds[k], counts.get(folds[k].marker) || 0);

    // Remove badge spans left behind inside placeholders of folds that
    // edits invalidated (their markers no longer appear among the live
    // fold marks), so stale counts can never remain in the DOM tree.
    var wrapper = this.cm.getWrapperElement && this.cm.getWrapperElement();
    if (wrapper) {
      var orphans = wrapper.querySelectorAll("." + BADGE_CLASS);
      for (var o = orphans.length - 1; o >= 0; --o) {
        var badge = orphans[o];
        if (!livePlaceholders.has(badge.parentNode) && badge.parentNode)
          badge.parentNode.removeChild(badge);
      }
    }
  };

  // Whether candidate is an ancestor (outer) of current.
  function isOuterFold(candidate, current) {
    var c = cmp(candidate.from, current.from);
    if (c < 0) return true;
    if (c > 0) return false;
    return cmp(candidate.to, current.to) >= 0;
  }

  function updateFoldBadge(fold, count) {
    var placeholder = placeholderNode(fold.marker);
    if (!placeholder) return;
    var badge = placeholder.querySelector("." + BADGE_CLASS);
    if (count > 0) {
      var text = String(count);
      if (!badge) {
        var doc = fold.marker.doc && fold.marker.doc.ownerDocument;
        badge = (doc || document).createElement("span");
        badge.className = BADGE_CLASS;
        placeholder.appendChild(badge);
      }
      if (badge.textContent !== text) badge.textContent = text;
      if (badge.getAttribute("data-count") !== text)
        badge.setAttribute("data-count", text);
    } else if (badge && badge.parentNode) {
      badge.parentNode.removeChild(badge);
    }
  }

  // ------------------------------------------------------------------
  // Option wiring and public extensions
  // ------------------------------------------------------------------

  function enable(cm) {
    if (cm.__foldReview) return cm.__foldReview;
    var controller = new ReviewController(cm);
    cm.__foldReview = controller;
    return controller;
  }

  function disable(cm) {
    var controller = cm.__foldReview;
    if (!controller) return;
    controller.destroy();
    cm.__foldReview = null;
  }

  CodeMirror.defineOption(OPTION_NAME, false, function(cm, value) {
    if (value) enable(cm);
    else disable(cm);
  });

  CodeMirror.defineExtension("getFoldChanges", function() {
    var controller = this.__foldReview;
    return controller ? controller.currentChanges() : [];
  });

  CodeMirror.defineExtension("reviewFoldChange", function(id) {
    var controller = this.__foldReview;
    return controller ? controller.review(id) : false;
  });

  CodeMirror.defineExtension("revealFoldChange", function(id) {
    var controller = this.__foldReview;
    return controller ? controller.reveal(id) : false;
  });

  // clearHistory replaces the native history; review state must not keep
  // records attached to the new branch. Wrap both the editor and the Doc
  // entry points (cm.clearHistory is a delegating wrapper captured when
  // the core loaded, so patch the CM prototype too).
  function patchClearHistory() {
    var CMProto = CodeMirror.prototype;
    if (CMProto && !CMProto[PATCH_FLAG]) {
      CMProto[PATCH_FLAG] = true;
      var origCmClear = CMProto.clearHistory;
      CMProto.clearHistory = function() {
        var result = origCmClear ? origCmClear.apply(this, arguments) : undefined;
        if (this.__foldReview) this.__foldReview.resetRecords();
        return result;
      };
    }

    var Doc = CodeMirror.Doc;
    var DocProto = Doc && Doc.prototype;
    if (DocProto && !DocProto[DOC_PATCH_FLAG]) {
      DocProto[DOC_PATCH_FLAG] = true;
      var origDocClear = DocProto.clearHistory;
      DocProto.clearHistory = function() {
        var result = origDocClear.apply(this, arguments);
        var cm = this.cm;
        if (cm && cm.__foldReview) cm.__foldReview.resetRecords();
        return result;
      };
    }
  }
  patchClearHistory();
});
