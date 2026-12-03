import { die } from "../internal";
export const PluginMapSet = "MapSet";
export const PluginPatches = "Patches";
export const PluginArrayMethods = "ArrayMethods";
export const PluginMove = "Move";
/** Plugin utilities */
const plugins = {};
export function getPlugin(pluginKey) {
    const plugin = plugins[pluginKey];
    if (!plugin) {
        die(0, pluginKey);
    }
    // @ts-ignore
    return plugin;
}
export let isPluginLoaded = (pluginKey) => !!plugins[pluginKey];
export let clearPlugin = (pluginKey) => {
    delete plugins[pluginKey];
};
export function loadPlugin(pluginKey, implementation) {
    if (!plugins[pluginKey])
        plugins[pluginKey] = implementation;
}
