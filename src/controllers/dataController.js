import eventEmitter from "../helpers/eventEmitter.js";
import search from "./searchController.js";
import { isCurrent, endRequest } from "./requestController.js";

/**
 * Read the label of a grouped record
 *
 * @param {Object} record - Group or item record
 *
 * @returns {String} - Record label
 */
const getRecordLabel = (record) => {
  if (record && typeof record === "object") {
    const label = record.label ?? record.value;
    return label === undefined || label === null ? "" : String(label);
  }
  return record === undefined || record === null ? "" : String(record);
};

/**
 * Match one record value with the configured search engine
 *
 * @param {String} query - User's search query string
 * @param {*} record - Value to match against
 * @param {Object} ctx - autoComplete.js context
 *
 * @returns {*} - Highlighted match, or a falsy value when not matched
 */
const matchValue = (query, record, ctx) => {
  const { searchEngine } = ctx;

  return typeof searchEngine === "function"
    ? searchEngine(query, record)
    : search(query, record, {
        mode: searchEngine,
        diacritics: ctx.diacritics,
        highlight: ctx.resultItem.highlight,
      });
};

/**
 * Find matches in a grouped data scope
 *
 * Items are matched against the configured keys, group rows against their
 * label. An empty query matches every record so both scopes stay browsable.
 *
 * @param {String} query - User's search query string
 * @param {Object} ctx - autoComplete.js context
 *
 * @returns {Object} - Feedback object with query, matches and results
 */
const findGroupedMatches = (query, ctx) => {
  const { data } = ctx;
  const matches = [];

  for (const record of data.store) {
    const isGroup = record && typeof record === "object" && record.kind === "group";

    if (isGroup) {
      const match = matchValue(query, getRecordLabel(record), ctx);

      if (match) matches.push({ match, value: record });
      continue;
    }

    if (data.keys) {
      for (const key of data.keys) {
        const value = record && typeof record === "object" ? record[key] : record;
        const match = matchValue(query, value, ctx);

        if (match) matches.push({ match, value: record, key });
      }
    } else {
      const match = matchValue(query, record, ctx);

      if (match) matches.push({ match, value: record });
    }
  }

  const filtered = data.filter ? data.filter(matches) : matches;

  return {
    query,
    matches: filtered,
    results: filtered.slice(0, ctx.resultsList.maxResults),
  };
};

/**
 * Get data from source
 *
 * @param {Object} ctx - autoComplete.js context
 * @param {String} query - User's search query string
 * @param {Object} [scope] - Group scope of the request
 * @param {String} [scope.groupId] - Current group id or null for root
 * @param {Number} [token] - Request identity in grouped mode
 *
 * @returns {String} - "ok" | "stale" | "error"
 */
const getData = async (ctx, query, scope, token) => {
  const { data } = ctx;

  if (data.cache && data.store) return "ok";

  if (!ctx.grouping) {
    try {
      data.store = typeof data.src === "function" ? data.src(query) : data.src;
      ctx.feedback = data.store = await data.store;
    } catch (error) {
      ctx.feedback = error;
      endRequest(ctx, token);
      return "error";
    }

    endRequest(ctx, token);

    /**
     * @emit {response} event on data request
     **/
    eventEmitter("response", ctx);

    return "ok";
  }

  const groupId = scope ? scope.groupId : null;
  let result;

  try {
    result = typeof data.src === "function" ? data.src(query, { groupId }) : data.src;
    result = await result;
  } catch (error) {
    // A late rejection cannot publish anything
    if (!isCurrent(ctx, token)) return "stale";

    ctx.feedback = { error };
    endRequest(ctx, token);

    return "error";
  }

  // A late success cannot publish anything
  if (!isCurrent(ctx, token)) return "stale";

  ctx.feedback = data.store = result;
  endRequest(ctx, token);

  /**
   * @emit {response} event on data request
   **/
  eventEmitter("response", ctx);

  return "ok";
};
/**
 * Find matches to "query"
 *
 * @param {String} query - User's search query string
 * @param {Object} ctx - autoComplete.js context
 */
const findMatches = (query, ctx) => {
  const { data } = ctx;

  if (ctx.grouping) {
    ctx.feedback = findGroupedMatches(query, ctx);

    /**
     * @emit {results} event on search response with matches
     **/
    eventEmitter("results", ctx);

    return;
  }

  const { searchEngine } = ctx;
  let matches = [];

  // Find matches from data source
  data.store.forEach((value, index) => {
    const find = (key) => {
      const record = key ? value[key] : value;

      const match =
        typeof searchEngine === "function"
          ? searchEngine(query, record)
          : search(query, record, {
              mode: searchEngine,
              diacritics: ctx.diacritics,
              highlight: ctx.resultItem.highlight,
            });

      if (!match) return;

      let result = { match, value };

      if (key) result.key = key;

      matches.push(result);
    };

    if (data.keys) {
      for (const key of data.keys) {
        find(key);
      }
    } else {
      find();
    }
  });

  // Find results matching to the query
  if (data.filter) matches = data.filter(matches);

  const results = matches.slice(0, ctx.resultsList.maxResults);

  // Prepare data feedback object
  ctx.feedback = { query, matches, results };

  /**
   * @emit {results} event on search response with matches
   **/
  eventEmitter("results", ctx);
};

export { getRecordLabel, getData, findMatches };
