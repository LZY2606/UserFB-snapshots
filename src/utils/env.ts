// Should be no imports here!

/**
 * The sentinel value returned by producers to replace the draft with undefined.
 */
export const NOTHING: unique symbol = Symbol.for("immer-nothing")

/**
 * To let Immer treat your class instances as plain immutable objects
 * (albeit with a custom prototype), you must define either an instance property
 * or a static property on each of your custom classes.
 *
 * Otherwise, your class instance will never be drafted, which means it won't be
 * safe to mutate in a produce callback.
 */
export const DRAFTABLE: unique symbol = Symbol.for("immer-draftable")

export const DRAFT_STATE: unique symbol = Symbol.for("immer-state")

/**
 * Symbol under which the opt-in array range-move auxiliary API is exposed
 * on draft proxies (`draft[MOVE_API](spec)`). Using a symbol avoids any
 * collision with user data properties named `move` / `moveRange`.
 */
export const MOVE_API: unique symbol = Symbol.for("immer-move-range-api")

/**
 * String method names under which the same move API is exposed on drafts,
 * but only when the draft's underlying state does not itself own a
 * property with that name (so user fields are never shadowed).
 */
export const MOVE_METHOD_NAMES = ["moveRange", "move"] as const
