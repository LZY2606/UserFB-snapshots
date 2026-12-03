import { create } from "../helpers/io.js";
import { getData } from "../controllers/dataController.js";
import { beginRequest } from "../controllers/requestController.js";
import { addEvents } from "../controllers/eventController.js";
import eventEmitter from "../helpers/eventEmitter.js";

/**
 * Initialization stage
 *
 * @param {Object} ctx - autoComplete.js context
 */
export default async function (ctx) {
  const { placeHolder, resultsList } = ctx;

  const parentAttrs = {
    role: "combobox",
    "aria-owns": resultsList.id,
    "aria-haspopup": true,
    "aria-expanded": false,
  };

  // Set "input" attributes
  create(ctx.input, {
    "aria-controls": resultsList.id,
    "aria-autocomplete": "both",
    ...(placeHolder && { placeholder: placeHolder }),
    ...(!ctx.wrapper && { ...parentAttrs }),
  });

  // Create wrapper element
  if (ctx.wrapper) ctx.wrapper = create("div", { around: ctx.input, class: ctx.name + "_wrapper", ...parentAttrs });

  if (resultsList)
    // Create new list element
    ctx.list = create(resultsList.tag, {
      dest: [resultsList.destination, resultsList.position],
      id: resultsList.id,
      role: "listbox",
      hidden: "hidden",
      ...(resultsList.class && { class: resultsList.class }),
    });

  // Grouped mode shows the active scope outside the list
  if (ctx.grouping) {
    const hintId = ctx.name + "_group_" + ctx.id;

    ctx.groupHint = create("div", {
      id: hintId,
      hidden: "hidden",
      role: "status",
      "aria-live": "polite",
      "aria-atomic": "true",
      ...((ctx.groupHintClass || ctx.name + "_group") && { class: ctx.groupHintClass || ctx.name + "_group" }),
    });

    // Insert the hint directly after the list, never inside it
    if (ctx.list) ctx.list.insertAdjacentElement("afterend", ctx.groupHint);
    else (ctx.wrapper || ctx.input).insertAdjacentElement("afterend", ctx.groupHint);
  }

  // Attach Events listeners
  addEvents(ctx);

  // Get the data from store
  if (ctx.data.cache) {
    beginRequest(ctx);
    await getData(ctx, null, null, ctx.requestToken);
  }

  /**
   * @emit {init} event on Initialization
   **/
  eventEmitter("init", ctx);
}
