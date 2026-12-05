/* Undo model for imports.
 *
 * A whole import is one undo entry, regardless of how large the fragment is.
 * The model tracks HTML snapshots, not per-character edits, so one call to
 * push() per imported fragment and one pop() per undo keeps the two in lockstep.
 * It has no DOM dependency, so the application checks can exercise the same
 * code in Node.
 */
(function () {
  "use strict";

  function createUndoModel() {
    const stack = [];
    return {
      push(previousHtml, meta) {
        stack.push({ html: previousHtml, meta: meta || {} });
        return stack.length;
      },
      undo() {
        if (!stack.length) return null;
        const entry = stack.pop();
        return entry;
      },
      get size() {
        return stack.length;
      },
      clear() {
        stack.length = 0;
      },
      peek() {
        return stack[stack.length - 1] || null;
      },
    };
  }

  if (typeof module !== "undefined" && module.exports) module.exports = {createUndoModel};
  if (typeof window !== "undefined") {
    window.DND = window.DND || {};
    window.DND.createUndoModel = createUndoModel;
  }
})();
