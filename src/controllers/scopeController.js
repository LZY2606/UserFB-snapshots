import { getData, findMatches } from "./dataController.js";
import { beginRequest, invalidate } from "./requestController.js";
import { render, close, clearActive, clearList, updateHint, restoreGroupCursor } from "./listController.js";

/**
 * Search the active scope (root or group)
 *
 * Every call claims a fresh request identity. A late success or rejection
 * from an older identity is ignored before it can touch any state.
 *
 * @param {Object} ctx - autoComplete.js context
 * @param {String} query - Search query value
 * @param {Object} [options] - Search options
 * @param {String} [options.restoreId] - Group id whose row should be restored
 *
 * @returns {String} - "ok" | "error" | "stale"
 */
const searchScope = async (ctx, query, options = {}) => {
  const token = beginRequest(ctx);

  const outcome = await getData(ctx, query, { groupId: ctx.currentGroup }, token);

  if (outcome === "stale") return "stale";

  if (outcome === "error") {
    const error = ctx.feedback.error;

    // Take down the stale list, keep the scope and the input value
    clearActive(ctx);
    clearList(ctx);
    close(ctx);

    /**
     * @emit {fetcherror} event when the current request fails
     **/
    ctx.input.dispatchEvent(
      new CustomEvent("fetcherror", {
        bubbles: true,
        detail: { error },
        cancelable: true,
      })
    );

    return "error";
  }

  findMatches(query, ctx);
  if (ctx.resultsList) render(ctx);

  if (options.restoreId !== undefined) restoreGroupCursor(ctx, options.restoreId);

  return "ok";
};

/**
 * Enter a group scope from a rendered group row
 *
 * The group row is a scope entry, not a selectable value: no "selection"
 * event is emitted and the group label is never written into the input.
 *
 * @param {Object} ctx - autoComplete.js context
 * @param {Object} record - Group record
 */
const enterGroup = (ctx, record) => {
  if (!record || record.kind !== "group") return false;
  if (typeof record.id !== "string" || !record.id) return false;
  if (ctx.currentGroup !== null) return false;

  // Remember the root query so it can be restored when leaving
  ctx.rootQuery = ctx.input.value;
  ctx.currentGroup = record.id;
  ctx.currentGroupLabel = record.label === undefined ? "" : String(record.label);

  // Clear the input and immediately take down the root list
  ctx.input.value = "";
  ctx.lastInputValue = "";
  // An invalid id never becomes a scope, but a malformed one is ignored silently
  clearActive(ctx);
  clearList(ctx);
  close(ctx);

  // Focus must remain inside the input
  if (typeof ctx.input.focus === "function") ctx.input.focus();

  // Show the scope name outside the list and announce it politely
  updateHint(ctx, ctx.currentGroupLabel, record.id);

  // Exactly one groupchange per actual scope transition
  ctx.input.dispatchEvent(
    new CustomEvent("groupchange", {
      bubbles: true,
      detail: { groupId: record.id, query: "" },
      cancelable: true,
    })
  );

  // Fetch the group candidates with an empty query
  return searchScope(ctx, "");
};

/**
 * Leave the current group scope and restore the root candidates
 *
 * @param {Object} ctx - autoComplete.js context
 */
const leaveGroup = (ctx) => {
  if (ctx.currentGroup === null) return false;

  const groupId = ctx.currentGroup;
  const query = ctx.rootQuery || "";

  ctx.currentGroup = null;
  ctx.currentGroupLabel = null;
  ctx.input.value = query;
  ctx.lastInputValue = query;
  clearActive(ctx);
  clearList(ctx);
  close(ctx);

  if (typeof ctx.input.focus === "function") ctx.input.focus();

  // Clear the scope hint and its polite live region
  updateHint(ctx, "", null);

  ctx.input.dispatchEvent(
    new CustomEvent("groupchange", {
      bubbles: true,
      detail: { groupId: null, query },
      cancelable: true,
    })
  );

  // Re-fetch root candidates, restoring the active group row when possible
  return searchScope(ctx, query, { restoreId: groupId });
};

export { searchScope, enterGroup, leaveGroup };
