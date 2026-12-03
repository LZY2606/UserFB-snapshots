import start from "../services/start.js";
import { debounce as debouncer } from "../helpers/io.js";
import { click, navigate, close } from "./listController.js";
import { invalidate } from "./requestController.js";

/**
 * Manage all given events
 *
 * @param {Object} events - List of events
 * @param {Function} callback - Callback function
 */
const eventsManager = (events, callback) => {
  for (const element in events) {
    for (const event in events[element]) {
      callback(element, event);
    }
  }
};

/**
 * Attach all events listeners
 *
 * @param {Object} ctx - autoComplete.js context
 */
const addEvents = (ctx) => {
  const { events } = ctx;

  // Without a debounce delay the search starts synchronously so "aria-busy"
  // reflects the pending request immediately after the event
  const run = ctx.debounce
    ? debouncer(() => start(ctx), ctx.debounce)
    : () => start(ctx);

  // Public events listeners list
  const publicEvents = (ctx.events = {
    input: {
      ...(events && events.input),
    },
    ...(ctx.resultsList && { list: events ? { ...events.list } : {} }),
  });

  // Private events listeners list
  const privateEvents = {
    input: {
      input(event) {
        // Text produced by an active IME composition must not fetch data
        if (ctx.composing || event.isComposing) return;
        // A trailing input event with the already searched value is a no-op
        if (ctx.input.value === ctx.lastInputValue) return;

        // A new query immediately revokes every older in-flight request,
        // even while the debounced search is still waiting
        invalidate(ctx);
        run();
      },
      keydown(event) {
        navigate(event, ctx);
      },
      blur() {
        close(ctx);
      },
      compositionstart() {
        // Entering a composition immediately revokes in-flight queries
        ctx.composing = true;
        invalidate(ctx);
      },
      compositionend() {
        ctx.composing = false;
        // Search once with the final composed text
        ctx.lastInputValue = ctx.input.value;
        start(ctx);
      },
    },
    list: {
      mousedown(event) {
        event.preventDefault();
      },
      click(event) {
        click(event, ctx);
      },
    },
  };

  // Populate all private events into public events list
  eventsManager(privateEvents, (element, event) => {
    // Do NOT populate any events except "input" If "resultsList" disabled
    if (!ctx.resultsList && event !== "input") return;
    // Do NOT overwrite public events
    if (publicEvents[element][event]) return;
    // Populate public events
    publicEvents[element][event] = privateEvents[element][event];
  });

  // Attach all public events
  eventsManager(publicEvents, (element, event) => {
    ctx[element].addEventListener(event, publicEvents[element][event]);
  });
};

/**
 * Remove all attached public events listeners
 *
 * @param {Object} ctx - autoComplete.js context
 */
const removeEvents = (ctx) => {
  eventsManager(ctx.events, (element, event) => {
    ctx[element].removeEventListener(event, ctx.events[element][event]);
  });
};

export { addEvents, removeEvents };
