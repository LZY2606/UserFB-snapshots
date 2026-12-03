import { create } from "../helpers/io.js";
import eventEmitter from "../helpers/eventEmitter.js";
import { invalidate } from "./requestController.js";

// String holders
const Expand = "aria-expanded";
const Active = "aria-activedescendant";
const Selected = "aria-selected";

/**
 * Data feedback object constructor
 *
 * @param {Object} ctx - autoComplete.js context
 * @param {Number} index - of the selected result item
 */
const feedback = (ctx, index) => {
  ctx.feedback.selection = {
    index,
    ...ctx.feedback.results[index],
  };
};

/**
 * Check whether a result is a group scope entry
 *
 * @param {Object} result - Search result
 *
 * @returns {Boolean} - Whether the result is a group record
 */
const isGroupRecord = (result) =>
  !!(result && result.value && typeof result.value === "object" && result.value.kind === "group");

/**
 * Reset the active result row
 *
 * @param {Object} ctx - autoComplete.js context
 */
const resetCursor = (ctx) => {
  ctx.cursor = -1;

  if (ctx.input) ctx.input.removeAttribute(Active);
};

/**
 * Remove the "selected" state from every rendered row
 *
 * @param {Object} ctx - autoComplete.js context
 */
const clearActive = (ctx) => {
  const { list, resultItem } = ctx;

  if (list && resultItem) {
    const cls = resultItem.selected ? resultItem.selected.split(" ") : false;
    const items = Array.from(list.getElementsByTagName(resultItem.tag));

    items.forEach((item) => {
      item.removeAttribute(Selected);

      if (cls) item.classList.remove(...cls);
    });
  }

  resetCursor(ctx);
};

/**
 * Clear the rendered list and its active row
 *
 * @param {Object} ctx - autoComplete.js context
 */
const clearList = (ctx) => {
  resetCursor(ctx);

  if (ctx.list) ctx.list.innerHTML = "";
};

/**
 * Render list of matching results
 *
 * @param {Object} ctx - autoComplete.js context
 */
const render = (ctx) => {
  const { resultsList, list, resultItem, feedback } = ctx;
  const { matches, results } = feedback;

  // Reset cursor and any stale active descendant
  resetCursor(ctx);

  // Clear list
  list.innerHTML = "";

  if (matches.length || resultsList.noResults) {
    const fragment = new DocumentFragment();

    // Generate results elements
    results.forEach((result, index) => {
      const group = ctx.grouping && isGroupRecord(result);

      // Create new list item
      const element = create(resultItem.tag, {
        id: `${resultItem.id}_${index}`,
        role: "option",
        innerHTML: result.match,
        inside: fragment,
        ...(resultItem.class && { class: resultItem.class }),
        ...(group && {
          "data-kind": "group",
          "data-group-id": String(result.value.id),
          tabindex: -1,
        }),
      });

      // If custom content is active pass params
      if (resultItem.element) resultItem.element(element, result);
    });

    // Add fragment of result items to DOM list
    list.append(fragment);

    // Run custom container function if active
    if (resultsList.element) resultsList.element(list, feedback);

    open(ctx);
  } else {
    // Check if there are NO results
    close(ctx);
  }
};

/**
 * Open closed list
 *
 * @param {Object} ctx - autoComplete.js context
 */
const open = (ctx) => {
  if (ctx.isOpen) return;
  // Set expanded attribute on the parent to true
  (ctx.wrapper || ctx.input).setAttribute(Expand, true);
  // Remove hidden attribute from list
  ctx.list.removeAttribute("hidden");
  // Set list to opened
  ctx.isOpen = true;

  /**
   * @emit {open} event after results list is opened
   **/
  eventEmitter("open", ctx);
};

/**
 * Close opened list
 *
 * @param {Object} ctx - autoComplete.js context
 */
const close = (ctx) => {
  // Closing revokes every pending request, even when already closed
  invalidate(ctx);

  if (!ctx.isOpen) return;
  // Set expanded attribute on the parent to false
  (ctx.wrapper || ctx.input).setAttribute(Expand, false);
  // Add input active descendant attribute
  ctx.input.setAttribute(Active, "");
  // Add hidden attribute from list
  ctx.list.setAttribute("hidden", "");
  // Set list to closed
  ctx.isOpen = false;

  /**
   * @emit {close} event after "resultsList" is closed
   **/
  eventEmitter("close", ctx);
};

/**
 * Go to result item by index
 *
 * @param {Number} index - of the selected result item
 * @param {Object} ctx - autoComplete.js context
 */
const goTo = (index, ctx) => {
  const { resultItem } = ctx;

  // List of result items
  const results = ctx.list.getElementsByTagName(resultItem.tag);
  // Selected result item Classes
  const cls = resultItem.selected ? resultItem.selected.split(" ") : false;

  if (ctx.isOpen && results.length) {
    // Previous cursor state
    const state = ctx.cursor;

    // Reset cursor to first item if exceeding end of list
    if (index >= results.length) index = 0;
    // Move cursor to the last item if exceeding beginning of list
    if (index < 0) index = results.length - 1;

    // Current cursor position
    ctx.cursor = index;

    if (state > -1 && results[state]) {
      // Remove "aria-selected" attribute from the item
      results[state].removeAttribute(Selected);
      // Remove "selected" class from the item
      if (cls) results[state].classList.remove(...cls);
    }

    // Set "aria-selected" value to true
    results[index].setAttribute(Selected, true);
    // Add "selected" class to the selected item
    if (cls) results[index].classList.add(...cls);

    // Set "aria-activedescendant" value to the selected item
    ctx.input.setAttribute(Active, results[ctx.cursor].id);

    // Scroll to selection
    ctx.list.scrollTop = results[index].offsetTop - ctx.list.clientHeight + results[index].clientHeight + 5;

    // Prepare Selection data feedback object
    ctx.feedback.cursor = ctx.cursor;
    feedback(ctx, index);

    /**
     * @emit {navigate} event on results list navigation
     **/
    eventEmitter("navigate", ctx);
  }
};

/**
 * Go to next result item
 *
 * @param {Object} ctx - autoComplete.js context
 */
const next = (ctx) => {
  goTo(ctx.cursor + 1, ctx);
};

/**
 * Go to previous result item
 *
 * @param {Object} ctx - autoComplete.js context
 */
const previous = (ctx) => {
  goTo(ctx.cursor - 1, ctx);
};

/**
 * Update the group scope hint and its polite live region
 *
 * @param {Object} ctx - autoComplete.js context
 * @param {String} label - Current group label
 * @param {String|null} groupId - Current group id
 */
const updateHint = (ctx, label, groupId) => {
  const { groupHint } = ctx;

  if (!groupHint) return;

  if (groupId) {
    groupHint.removeAttribute("hidden");
    groupHint.setAttribute("data-group-id", groupId);
    groupHint.textContent = label || "";
  } else {
    groupHint.setAttribute("hidden", "");
    groupHint.removeAttribute("data-group-id");
    groupHint.textContent = "";
  }
};

/**
 * Restore the active row of a group option by its id
 *
 * @param {Object} ctx - autoComplete.js context
 * @param {String} groupId - Group id to restore
 */
const restoreGroupCursor = (ctx, groupId) => {
  const results = (ctx.feedback && ctx.feedback.results) || [];
  const index = results.findIndex(
    (record) => isGroupRecord(record) && String(record.value.id) === String(groupId)
  );

  // When the original group option still exists, restore it by id
  if (index > -1) goTo(index, ctx);
  else clearActive(ctx);
};

/**
 * Select result item with given index or current cursor
 *
 * @param {Object} ctx - autoComplete.js context
 * @param {Object} event - of selection
 * @param {Number} index - of the selected result item
 */
const select = (ctx, event, index) => {
  // Check if cursor within list range
  index = index >= 0 ? index : ctx.cursor;

  // Prevent empty selection
  if (index < 0) return;

  // Never act while an IME composition is active
  if (ctx.composing) return;

  const current = ctx.feedback && ctx.feedback.results ? ctx.feedback.results[index] : undefined;

  // Only rows of the currently published list are selectable
  if (!current || !ctx.isOpen) return;

  if (ctx.grouping && isGroupRecord(current)) {
    // A group row is a scope entry, never a submitted value
    ctx.onGroupEnter(current.value);
    return;
  }

  // Prepare Selection data feedback object
  ctx.feedback.event = event;
  feedback(ctx, index);

  /**
   * @emit {selection} event on result item selection
   **/
  eventEmitter("selection", ctx);

  close(ctx);
};

/**
 * Click selection handler
 *
 * @param {Object} event - "Click" event object
 * @param {Object} ctx - autoComplete.js context
 */
const click = (event, ctx) => {
  // A list shown before composition is kept but cannot be selected from
  if (ctx.composing || event.isComposing) return;

  const itemTag = ctx.resultItem.tag.toUpperCase();
  const items = Array.from(ctx.list.querySelectorAll(itemTag));
  const item = event.target.closest(itemTag);

  // Check if clicked item is a "result" item
  if (item && item.nodeName === itemTag) {
    select(ctx, event, items.indexOf(item));
  }
};

/**
 * List navigation handler
 *
 * @param {Object} event - "keydown" press event Object
 * @param {Object} ctx - autoComplete.js context
 */
const navigate = (event, ctx) => {
  // Composition keys belong to the IME, not to the candidate list
  if (ctx.composing || event.isComposing) return;

  // Check pressed key
  switch (event.keyCode) {
    // Down/Up arrow
    case 40:
    case 38:
      event.preventDefault();
      // Move cursor based on pressed key
      event.keyCode === 40 ? next(ctx) : previous(ctx);

      break;
    // Enter
    case 13:
      if (!ctx.submit) event.preventDefault();
      // If cursor moved
      if (ctx.cursor >= 0) select(ctx, event);

      break;
    // Tab
    case 9:
      // Select on Tab if enabled
      if (ctx.resultsList.tabSelect && ctx.cursor >= 0) select(ctx, event);

      break;
    // Esc
    case 27:
      // Inside a group scope, Escape leaves the group
      if (ctx.grouping && ctx.currentGroup !== null) {
        ctx.onGroupLeave();
        break;
      }

      // Clear "input" value
      ctx.input.value = "";

      /**
       * @emit {clear} event on input clear
       **/
      eventEmitter("clear", ctx);

      close(ctx);
      break;
  }
};

export {
  render,
  open,
  close,
  click,
  navigate,
  goTo,
  next,
  previous,
  select,
  isGroupRecord,
  resetCursor,
  clearActive,
  clearList,
  updateHint,
  restoreGroupCursor,
};
