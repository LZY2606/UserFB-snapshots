import { getData, findMatches } from "../controllers/dataController.js";
import { render, close } from "../controllers/listController.js";
import { beginRequest } from "../controllers/requestController.js";
import { searchScope } from "../controllers/scopeController.js";
import { getQuery, checkTrigger } from "../helpers/io.js";

/**
 * Start stage
 *
 * @param {Object} ctx - autoComplete.js context
 * @param {String} q - API search query value
 * @param {Object} [options] - Search options
 * @param {String} [options.restoreId] - Group id whose row should be restored
 */
export default async function (ctx, q, options = {}) {
  // Never start a data source while the IME is composing
  if (ctx.composing) return;

  // Read the query from the input unless an explicit value is given
  const rawQuery = q === undefined || q === null ? getQuery(ctx.input) : String(q);
  let queryVal = ctx.query ? ctx.query(rawQuery) : rawQuery;

  // Get trigger decision
  const condition = checkTrigger(queryVal, ctx.trigger, ctx.threshold);

  // Validate trigger condition
  if (!condition) {
    // Close open list
    close(ctx);
    return;
  }

  // Remember the raw input value: a trailing input event with the same
  // value (as produced right after compositionend) must not fetch again
  ctx.lastInputValue = rawQuery;

  // Grouped mode has its own scope aware request pipeline
  if (ctx.grouping) {
    await searchScope(ctx, queryVal, options);
    return;
  }

  // Claim the request identity; older requests lose publishing rights
  beginRequest(ctx);

  // Get from source
  await getData(ctx, queryVal, null, ctx.requestToken);
  // Check if data fetch failed
  if (ctx.feedback instanceof Error) return;

  // Find matching results to the query
  findMatches(queryVal, ctx);
  // Render "resultsList"
  if (ctx.resultsList) render(ctx);
}
