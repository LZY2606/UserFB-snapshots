// Request state holder
const Busy = "aria-busy";

/**
 * Revoke the publishing rights of every request started so far
 *
 * @param {Object} ctx - autoComplete.js context
 */
const invalidate = (ctx) => {
  ctx.requestToken = (ctx.requestToken || 0) + 1;

  if (ctx.input) ctx.input.removeAttribute(Busy);
};

/**
 * Claim a fresh request identity and mark the input busy
 *
 * @param {Object} ctx - autoComplete.js context
 *
 * @returns {Number} - Current request token
 */
const beginRequest = (ctx) => {
  invalidate(ctx);

  if (ctx.input) ctx.input.setAttribute(Busy, true);

  return ctx.requestToken;
};

/**
 * Check if a request is still allowed to publish its outcome
 *
 * @param {Object} ctx - autoComplete.js context
 * @param {Number} token - Request token to check
 *
 * @returns {Boolean} - Whether the request is the current one
 */
const isCurrent = (ctx, token) => token === ctx.requestToken;

/**
 * Release the busy state of a completed current request
 *
 * @param {Object} ctx - autoComplete.js context
 * @param {Number} token - Request token that completed
 */
const endRequest = (ctx, token) => {
  if (!isCurrent(ctx, token)) return;

  if (ctx.input) ctx.input.removeAttribute(Busy);
};

export { invalidate, beginRequest, isCurrent, endRequest };
