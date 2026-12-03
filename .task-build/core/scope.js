import { getPlugin, isPluginLoaded, PluginMapSet, PluginPatches, PluginArrayMethods, PluginMove } from "../internal";
let currentScope;
export let getCurrentScope = () => currentScope;
let createScope = (parent_, immer_) => ({
    drafts_: [],
    parent_,
    immer_,
    // Whenever the modified draft contains a draft from another scope, we
    // need to prevent auto-freezing so the unowned draft can be finalized.
    canAutoFreeze_: true,
    unfinalizedDrafts_: 0,
    handledSet_: undefined,
    processedForPatches_: undefined,
    moveRecords_: [],
    mapSetPlugin_: isPluginLoaded(PluginMapSet)
        ? getPlugin(PluginMapSet)
        : undefined,
    arrayMethodsPlugin_: isPluginLoaded(PluginArrayMethods)
        ? getPlugin(PluginArrayMethods)
        : undefined,
    movePlugin_: isPluginLoaded(PluginMove) ? getPlugin(PluginMove) : undefined
});
export function usePatchesInScope(scope, patchListener) {
    if (patchListener) {
        scope.patchPlugin_ = getPlugin(PluginPatches); // assert we have the plugin
        scope.patches_ = [];
        scope.inversePatches_ = [];
        scope.patchListener_ = patchListener;
    }
}
export function revokeScope(scope) {
    leaveScope(scope);
    scope.drafts_.forEach(revokeDraft);
    // @ts-ignore
    scope.drafts_ = null;
}
export function leaveScope(scope) {
    if (scope === currentScope) {
        currentScope = scope.parent_;
    }
}
export let enterScope = (immer) => (currentScope = createScope(currentScope, immer));
function revokeDraft(state) {
    if (state.type_ === 0 /* ArchType.Object */ || state.type_ === 1 /* ArchType.Array */)
        state.revoke_();
    else
        state.revoked_ = true;
}
