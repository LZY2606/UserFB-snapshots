define(['../events'], function (eventNames) {

  'use strict';

  var GAP_TEXT = '…';
  var GAP_ATTR = 'data-comment-gap';

  /**
   * Creates a review projection of a Scribe instance. The full document stays
   * in `scribe.el`; `host` shows only the union of the active comment ranges,
   * replacing every hidden run with a single `span[data-comment-gap]` ellipsis.
   * Comment positions are UTF-16 half-open intervals over the whole text, read
   * in DOM order, where paragraph boundaries and BR elements each count as one
   * newline.
   */
  function createCommentView(scribe, host, comments) {
    var document = host.ownerDocument;
    var destroyed = false;

    var state = comments.map(function (c) {
      return {id: c.id, body: c.body, from: c.from, to: c.to, status: 'attached'};
    });
    var activeIds = [];
    var pendingCursor = null;

    // Projection mappings, rebuilt together with the host DOM.
    var model = {units: [], paragraphs: [], length: 0};
    var visible = [];
    var hostToSource = [0];
    var sourceToHost = [0];

    function cloneComment(c) {
      return {id: c.id, body: c.body, from: c.from, to: c.to, status: c.status};
    }

    // The source editor is not editable while the view is mounted.
    var previousEditable = scribe.el.getAttribute('contenteditable');
    scribe.el.setAttribute('contenteditable', 'false');

    // ------------------------------------------------------------------
    // Source model: one unit per text character, per BR and per paragraph
    // separator.
    // ------------------------------------------------------------------

    function buildModel() {
      var units = [];
      var paragraphs = [];
      var blocks = [];
      for (var i = 0; i < scribe.el.childNodes.length; i++) {
        var child = scribe.el.childNodes[i];
        if (child.nodeType === 1 && child.nodeName === 'P') {
          blocks.push(child);
        }
      }
      if (!blocks.length) {
        blocks.push(scribe.el);
      }

      function walkInline(node) {
        for (var i = 0; i < node.childNodes.length; i++) {
          var child = node.childNodes[i];
          if (child.nodeType === 3) {
            for (var k = 0; k < child.data.length; k++) {
              units.push({type: 'text', node: child, offset: k});
            }
          } else if (child.nodeType === 1 && child.nodeName === 'BR') {
            units.push({type: 'br', node: child});
          } else if (child.nodeType === 1) {
            walkInline(child);
          }
        }
      }

      blocks.forEach(function (p, index) {
        if (index > 0) {
          units.push({type: 'sep'});
        }
        var start = units.length;
        walkInline(p);
        paragraphs.push({el: p, start: start, end: units.length});
      });

      return {units: units, paragraphs: paragraphs, length: units.length};
    }

    // Merged union of the active, still-attached comment intervals.
    function computeUnion() {
      var intervals = [];
      state.forEach(function (c) {
        if (activeIds.indexOf(c.id) === -1) {
          return;
        }
        if (c.status !== 'attached' || c.from >= c.to) {
          return;
        }
        intervals.push([Math.max(0, c.from), Math.min(model.length, c.to)]);
      });
      intervals.sort(function (a, b) { return a[0] - b[0] || a[1] - b[1]; });
      var merged = [];
      intervals.forEach(function (interval) {
        var last = merged[merged.length - 1];
        if (last && interval[0] <= last[1]) {
          last[1] = Math.max(last[1], interval[1]);
        } else {
          merged.push([interval[0], interval[1]]);
        }
      });
      return merged;
    }

    // ------------------------------------------------------------------
    // Projection
    // ------------------------------------------------------------------

    function rebuild() {
      var selection = document.getSelection();
      if (selection && selection.rangeCount && selection.anchorNode && host.contains(selection.anchorNode)) {
        selection.removeAllRanges();
      }
      host.innerHTML = '';

      model = buildModel();
      var union = computeUnion();
      visible = [];
      var i, k;
      for (i = 0; i < model.length; i++) {
        visible.push(false);
      }
      union.forEach(function (interval) {
        for (var u = interval[0]; u < interval[1]; u++) {
          visible[u] = true;
        }
      });

      hostToSource = [0];
      sourceToHost = [];
      for (i = 0; i <= model.length; i++) {
        sourceToHost.push(-1);
      }
      sourceToHost[0] = 0;
      var hostOffset = 0;
      var renderedAny = false;

      model.paragraphs.forEach(function (para) {
        // Maximal runs of equal visibility inside this paragraph.
        var segments = [];
        var u = para.start;
        while (u < para.end) {
          var v = u;
          while (v < para.end && visible[v] === visible[u]) {
            v++;
          }
          segments.push({visible: visible[u], from: u, to: v});
          u = v;
        }
        var hasVisible = segments.some(function (segment) { return segment.visible; });
        if (!hasVisible) {
          // Purely empty paragraphs are not shown; positions inside them snap
          // to the current host position.
          for (k = para.start; k <= para.end; k++) {
            sourceToHost[k] = hostOffset;
          }
          return;
        }
        if (renderedAny) {
          var sep = para.start - 1;
          hostToSource[hostOffset] = sep;
          sourceToHost[sep] = hostOffset;
          hostOffset++;
          hostToSource[hostOffset] = sep + 1;
          sourceToHost[sep + 1] = hostOffset;
        }

        var pClone = document.createElement('p');
        var stack = [];

        // Opens clones of the inline ancestors of `node` and returns the
        // element to append projection content to.
        function openTo(node) {
          var chain = [];
          var n = node.parentNode;
          while (n && n !== para.el) {
            chain.unshift(n);
            n = n.parentNode;
          }
          var common = 0;
          while (common < stack.length && common < chain.length && stack[common].src === chain[common]) {
            common++;
          }
          stack.length = common;
          for (var c = common; c < chain.length; c++) {
            var clone = chain[c].cloneNode(false);
            (stack.length ? stack[stack.length - 1].clone : pClone).appendChild(clone);
            stack.push({src: chain[c], clone: clone});
          }
          return stack.length ? stack[stack.length - 1].clone : pClone;
        }

        segments.forEach(function (segment) {
          if (!segment.visible) {
            // One non-editable ellipsis per contiguous hidden run.
            stack.length = 0;
            var gap = document.createElement('span');
            gap.setAttribute(GAP_ATTR, '');
            gap.setAttribute('contenteditable', 'false');
            gap.textContent = GAP_TEXT;
            pClone.appendChild(gap);
            hostToSource[hostOffset] = segment.from;
            if (sourceToHost[segment.from] === -1) {
              sourceToHost[segment.from] = hostOffset;
            }
            for (k = segment.from + 1; k < segment.to; k++) {
              sourceToHost[k] = hostOffset;
            }
            hostOffset++;
            hostToSource[hostOffset] = segment.to;
            sourceToHost[segment.to] = hostOffset;
            return;
          }
          var u2 = segment.from;
          while (u2 < segment.to) {
            var unit = model.units[u2];
            if (unit.type === 'br') {
              openTo(unit.node).appendChild(document.createElement('br'));
              sourceToHost[u2] = hostOffset;
              hostToSource[hostOffset] = u2;
              hostOffset++;
              hostToSource[hostOffset] = u2 + 1;
              sourceToHost[u2 + 1] = hostOffset;
              u2++;
              continue;
            }
            var node = unit.node;
            var v2 = u2;
            while (v2 < segment.to && model.units[v2].type === 'text' && model.units[v2].node === node) {
              v2++;
            }
            var sink = openTo(node);
            sink.appendChild(document.createTextNode(node.data.slice(model.units[u2].offset, model.units[u2].offset + (v2 - u2))));
            for (k = u2; k < v2; k++) {
              sourceToHost[k] = hostOffset;
              hostToSource[hostOffset] = k;
              hostOffset++;
            }
            hostToSource[hostOffset] = v2;
            sourceToHost[v2] = hostOffset;
            u2 = v2;
          }
        });

        host.appendChild(pClone);
        renderedAny = true;
      });

      // Any boundary not covered above (e.g. separators next to omitted
      // paragraphs) snaps to the preceding host position.
      for (i = 1; i <= model.length; i++) {
        if (sourceToHost[i] === -1) {
          sourceToHost[i] = sourceToHost[i - 1];
        }
      }
    }

    // ------------------------------------------------------------------
    // Host text offsets. A host text position counts every visible
    // character, one per ellipsis, one per visible BR and one newline
    // between rendered paragraphs.
    // ------------------------------------------------------------------

    function sizeOf(node) {
      if (node.nodeType === 3) {
        return node.data.length;
      }
      if (node.nodeType !== 1) {
        return 0;
      }
      if (node.hasAttribute(GAP_ATTR) || node.nodeName === 'BR') {
        return 1;
      }
      var size = 0;
      for (var i = 0; i < node.childNodes.length; i++) {
        size += sizeOf(node.childNodes[i]);
      }
      return size;
    }

    function domToHostOffset(node, offset) {
      var acc = 0;
      var result = -1;

      function accumulate(n) {
        if (result !== -1) {
          return;
        }
        if (n.nodeType === 3) {
          if (node === n) {
            result = acc + offset;
          }
          acc += n.data.length;
          return;
        }
        if (n.nodeType !== 1) {
          return;
        }
        if (n.hasAttribute(GAP_ATTR)) {
          if (node === n || node === n.firstChild) {
            result = acc + (offset > 0 ? 1 : 0);
          }
          acc += 1;
          return;
        }
        if (n.nodeName === 'BR') {
          acc += 1;
          return;
        }
        var kids = n.childNodes;
        for (var i = 0; i < kids.length; i++) {
          if (result !== -1) {
            return;
          }
          if (node === n && offset === i) {
            result = acc;
            return;
          }
          accumulate(kids[i]);
        }
        if (result === -1 && node === n && offset === kids.length) {
          result = acc;
        }
      }

      var kids = host.childNodes;
      for (var i = 0; i < kids.length; i++) {
        if (result !== -1) {
          break;
        }
        if (i > 0) {
          acc += 1; // paragraph separator
        }
        if (node === host && offset === i) {
          result = acc;
          break;
        }
        accumulate(kids[i]);
      }
      if (result === -1 && node === host && offset === kids.length) {
        result = acc;
      }
      return result;
    }

    function hostOffsetToDOM(h) {
      var acc = 0;
      var result = null;

      function walk(el) {
        var kids = el.childNodes;
        for (var i = 0; i < kids.length; i++) {
          if (result) {
            return;
          }
          if (h === acc) {
            result = {node: el, offset: i};
            return;
          }
          var kid = kids[i];
          var size = sizeOf(kid);
          if (h < acc + size) {
            if (kid.nodeType === 3) {
              result = {node: kid, offset: h - acc};
            } else {
              walk(kid);
            }
            return;
          }
          acc += size;
        }
        if (!result && h === acc) {
          result = {node: el, offset: kids.length};
        }
      }

      var kids = host.childNodes;
      for (var i = 0; i < kids.length; i++) {
        if (result) {
          break;
        }
        if (i > 0) {
          if (h === acc) {
            result = {node: host, offset: i};
            break;
          }
          acc += 1; // paragraph separator
        }
        if (h === acc) {
          result = {node: host, offset: i};
          break;
        }
        var size = sizeOf(kids[i]);
        if (h < acc + size) {
          walk(kids[i]);
          break;
        }
        acc += size;
      }
      if (!result) {
        result = {node: host, offset: kids.length};
      }
      return result;
    }

    function inlineText(el) {
      var out = '';
      for (var i = 0; i < el.childNodes.length; i++) {
        var node = el.childNodes[i];
        if (node.nodeType === 3) {
          out += node.data;
        } else if (node.nodeType !== 1) {
          continue;
        } else if (node.hasAttribute(GAP_ATTR)) {
          out += GAP_TEXT;
        } else if (node.nodeName === 'BR') {
          out += '\n';
        } else {
          out += inlineText(node);
        }
      }
      return out;
    }

    function computeVisibleText() {
      var parts = [];
      for (var i = 0; i < host.childNodes.length; i++) {
        var node = host.childNodes[i];
        if (node.nodeType === 1 && node.nodeName === 'P') {
          parts.push(inlineText(node));
        }
      }
      return parts.join('\n');
    }

    // ------------------------------------------------------------------
    // History. Every Scribe history item transacted while the view is
    // mounted is tagged with the comment ranges and the cursor (as source
    // offsets) that belong to its content, so undo/redo restores them
    // together with the document.
    // ------------------------------------------------------------------

    function onContentChanged() {
      if (destroyed) {
        return;
      }
      var cursor = null;
      var item = scribe._lastItem || null;
      if (item && item._commentViewState) {
        state = item._commentViewState.comments.map(cloneComment);
        cursor = item._commentViewState.cursor;
      } else if (item) {
        item._commentViewState = {comments: state.map(cloneComment), cursor: pendingCursor};
        cursor = pendingCursor;
      }
      pendingCursor = null;
      rebuild();
      if (cursor) {
        placeCursor(cursor);
      }
    }

    // ------------------------------------------------------------------
    // Editing
    // ------------------------------------------------------------------

    // DOM position immediately before the given source unit.
    function boundaryBeforeUnit(index) {
      var unit = model.units[index];
      if (unit.type === 'text') {
        return {node: unit.node, offset: unit.offset};
      }
      var parent = unit.node.parentNode;
      var i = 0;
      while (parent.childNodes[i] !== unit.node) {
        i++;
      }
      return {node: parent, offset: i};
    }

    // Deletes the given source units. Only the selected characters are
    // removed; hidden content between the fragments is left untouched.
    // Returns the text nodes that lost characters.
    function applyDeletions(delSet) {
      var touched = [];
      var byNode = [];
      delSet.forEach(function (i) {
        var unit = model.units[i];
        if (unit.type === 'br') {
          if (unit.node.parentNode) {
            unit.node.parentNode.removeChild(unit.node);
          }
          return;
        }
        var entry = null;
        for (var t = 0; t < byNode.length; t++) {
          if (byNode[t].node === unit.node) {
            entry = byNode[t];
            break;
          }
        }
        if (!entry) {
          entry = {node: unit.node, offsets: []};
          byNode.push(entry);
          touched.push(unit.node);
        }
        entry.offsets.push(unit.offset);
      });
      byNode.forEach(function (entry) {
        var offsets = entry.offsets;
        var runs = [];
        var s = offsets[0];
        var p = offsets[0];
        for (var i = 1; i < offsets.length; i++) {
          if (offsets[i] === p + 1) {
            p = offsets[i];
            continue;
          }
          runs.push([s, p]);
          s = p = offsets[i];
        }
        runs.push([s, p]);
        for (var r = runs.length - 1; r >= 0; r--) {
          entry.node.deleteData(runs[r][0], runs[r][1] - runs[r][0] + 1);
        }
      });
      return touched;
    }

    function insertFragment(bookmark, fragment) {
      var node = bookmark.node;
      if (node.nodeType === 3) {
        var parent = node.parentNode;
        var before = bookmark.offset < node.data.length ? node.splitText(bookmark.offset) : node.nextSibling;
        parent.insertBefore(fragment, before);
      } else {
        node.insertBefore(fragment, node.childNodes[bookmark.offset] || null);
      }
    }

    function countUnits(node) {
      var count = 0;
      for (var i = 0; i < node.childNodes.length; i++) {
        var child = node.childNodes[i];
        if (child.nodeType === 3) {
          count += child.data.length;
        } else if (child.nodeType === 1 && child.nodeName === 'BR') {
          count += 1;
        } else if (child.nodeType === 1) {
          count += countUnits(child);
        }
      }
      return count;
    }

    // Maps every comment through the actual deletion intervals and the
    // single insertion. `P` and `L` are the insertion point (in pre-edit
    // coordinates) and the inserted length.
    function adjustComments(delIntervals, P, L) {
      function mapPos(x) {
        var mapped = x;
        for (var i = 0; i < delIntervals.length; i++) {
          var d = delIntervals[i];
          if (x > d[0]) {
            mapped -= Math.min(x, d[1]) - d[0];
          }
        }
        return mapped;
      }
      state.forEach(function (c) {
        if (c.status === 'empty') {
          // An empty comment never absorbs new text: its anchor maps through
          // the deletions (collapsing to a deletion start when inside one),
          // then an insertion exactly on the anchor pushes it to the end of
          // the inserted content (right affinity).
          var a = mapPos(c.from);
          if (a >= P) {
            a += L;
          }
          c.from = c.to = a;
          return;
        }
        var newFrom = mapPos(c.from);
        var newTo = mapPos(c.to);
        // An insertion inside the comment or exactly at its start belongs to
        // the comment; exactly at its end it does not.
        if (c.from > P) {
          newFrom += L;
        }
        if (c.to > P) {
          newTo += L;
        }
        c.from = newFrom;
        c.to = newTo;
        if (c.from >= c.to) {
          c.from = c.to;
          c.status = 'empty';
        }
      });
    }

    // The cursor is resolved as a source bookmark first and only then
    // translated into the fresh projection DOM.
    function placeCursor(tag) {
      var max = model.length;
      var a = sourceToHost[Math.max(0, Math.min(tag.start, max))];
      var b = sourceToHost[Math.max(0, Math.min(tag.end, max))];
      if (a === undefined || b === undefined || a < 0 || b < 0) {
        return;
      }
      var pa = hostOffsetToDOM(a);
      var pb = hostOffsetToDOM(b);
      var range = document.createRange();
      range.setStart(pa.node, pa.offset);
      range.setEnd(pb.node, pb.offset);
      var selection = document.getSelection();
      selection.removeAllRanges();
      selection.addRange(range);
    }

    function setActive(ids) {
      if (destroyed) {
        return;
      }
      activeIds = (ids || []).slice();
      rebuild();
    }

    function replace(range, html) {
      if (destroyed) {
        return false;
      }
      if (!range || range.collapsed) {
        return false;
      }
      if (!host.contains(range.startContainer) || !host.contains(range.endContainer)) {
        return false;
      }
      var hs = domToHostOffset(range.startContainer, range.startOffset);
      var he = domToHostOffset(range.endContainer, range.endOffset);
      if (hs < 0 || he < 0 || hs === he) {
        return false;
      }
      if (hs > he) {
        var tmp = hs;
        hs = he;
        he = tmp;
      }
      var s = hostToSource[hs];
      var e = hostToSource[he];

      // Only the selected, currently visible source characters are deleted;
      // an ellipsis is not a deletable source character.
      var delSet = [];
      for (var i = s; i < e; i++) {
        if (visible[i] && model.units[i].type !== 'sep') {
          delSet.push(i);
        }
      }
      if (!delSet.length) {
        return false;
      }

      // The insertion is sanitized/normalized exactly once, before anything
      // is mutated, so a throwing formatter or an empty result leaves the
      // document, the projection, the cursor and the redo stack untouched.
      var formatted = scribe._htmlFormatterFactory.format(html);
      if (!formatted) {
        return false;
      }

      var delIntervals = [];
      var runStart = delSet[0];
      var prev = delSet[0];
      for (i = 1; i < delSet.length; i++) {
        if (delSet[i] === prev + 1) {
          prev = delSet[i];
          continue;
        }
        delIntervals.push([runStart, prev + 1]);
        runStart = prev = delSet[i];
      }
      delIntervals.push([runStart, prev + 1]);

      var P = delSet[0];
      var bookmark = boundaryBeforeUnit(P);

      var probe = document.createRange();
      probe.setStart(scribe.el, 0);
      var fragment = probe.createContextualFragment(formatted);
      // The normalize phase wraps orphan inline content in a P element. The
      // insertion goes into an inline position, so that single wrapper is
      // unwrapped again.
      if (fragment.childNodes.length === 1 && fragment.firstChild.nodeName === 'P') {
        var wrapper = fragment.firstChild;
        var unwrapped = document.createDocumentFragment();
        while (wrapper.firstChild) {
          unwrapped.appendChild(wrapper.firstChild);
        }
        fragment = unwrapped;
      }
      var L = countUnits(fragment);

      // The undo step restores the pre-replace selection as well, so store it
      // (as source offsets) on the history item undo will return to.
      if (scribe._lastItem && scribe._lastItem._commentViewState) {
        scribe._lastItem._commentViewState.cursor = {start: s, end: e};
      }
      pendingCursor = {start: P + L, end: P + L};

      // One successful replace is exactly one step in the original
      // UndoManager: never merge it with a neighbouring transaction.
      scribe._merge = false;
      clearTimeout(scribe._mergeTimer);
      scribe.transactionManager.run(function () {
        var touched = applyDeletions(delSet);
        insertFragment(bookmark, fragment);
        touched.forEach(function (n) {
          if (n.data === '' && n.parentNode) {
            n.parentNode.removeChild(n);
          }
        });
        adjustComments(delIntervals, P, L);
        rebuild();
        placeCursor(pendingCursor);
      });
      return true;
    }

    function snapshot() {
      return {
        html: scribe.getContent(),
        comments: state.map(cloneComment),
        active: activeIds.slice(),
        visibleText: computeVisibleText()
      };
    }

    function destroy() {
      if (destroyed) {
        return;
      }
      destroyed = true;
      scribe.off(eventNames.contentChanged, onContentChanged);
      if (previousEditable === null) {
        scribe.el.removeAttribute('contenteditable');
      } else {
        scribe.el.setAttribute('contenteditable', previousEditable);
      }
      var selection = document.getSelection();
      if (selection && selection.rangeCount && selection.anchorNode && host.contains(selection.anchorNode)) {
        selection.removeAllRanges();
      }
      host.innerHTML = '';
    }

    scribe.on(eventNames.contentChanged, onContentChanged);
    if (scribe._lastItem) {
      scribe._lastItem._commentViewState = {comments: state.map(cloneComment), cursor: null};
    }
    rebuild();

    return {
      setActive: setActive,
      replace: replace,
      snapshot: snapshot,
      destroy: destroy
    };
  }

  return createCommentView;

});
