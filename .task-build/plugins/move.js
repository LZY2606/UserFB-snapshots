import { enablePatches } from "./patches";
/**
 * Opt-in enablement for Immer's direct array range-move patch operation.
 *
 * Call once before using the draft move auxiliary API (`draft.moveRange`,
 * `draft[MOVE_API]` or the standalone `moveRange(draft, spec)`) and before
 * consuming `move` patches with `applyPatches`.
 *
 * Enabling turns recorded range moves into a single `{op: "move", ...}`
 * patch (plus inverse move) instead of the legacy positional
 * add/remove/replace diff. Without this option (or without calling the
 * move API at all), patch generation keeps the historical format.
 */
export function enableMovePatches() {
    enablePatches({ move: true });
}
