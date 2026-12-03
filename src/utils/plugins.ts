import {
	ImmerState,
	Patch,
	Drafted,
	ImmerBaseState,
	AnyMap,
	AnySet,
	ArchType,
	die,
	ImmerScope,
	ProxyArrayState
} from "../internal"

export const PluginMapSet = "MapSet"
export const PluginPatches = "Patches"
export const PluginArrayMethods = "ArrayMethods"
export const PluginMove = "Move"

export type PatchesPlugin = {
	generatePatches_(
		state: ImmerState,
		basePath: PatchPath,
		rootScope: ImmerScope
	): void
	generateReplacementPatches_(
		base: any,
		replacement: any,
		rootScope: ImmerScope
	): void
	applyPatches_<T>(draft: T, patches: readonly Patch[]): T
	getPath: (state: ImmerState) => PatchPath | null
	/**
	 * Runs after all per-state patch generation so that explicit `move`
	 * patches can be ordered ahead of nested patches that reference the
	 * post-move positions, and move inverses after their nested inverses.
	 */
	assemblePatches_?: (scope: ImmerScope) => void
}

export type MapSetPlugin = {
	proxyMap_<T extends AnyMap>(target: T, parent?: ImmerState): [T, ImmerState]
	proxySet_<T extends AnySet>(target: T, parent?: ImmerState): [T, ImmerState]
	fixSetContents: (state: ImmerState) => void
}

export type ArrayMethodsPlugin = {
	createMethodInterceptor: (state: ProxyArrayState, method: string) => Function
	isArrayOperationMethod: (method: string) => boolean
	isMutatingArrayMethod: (method: string) => boolean
}

/**
 * One recorded array segment move performed through the draft `move` API.
 * The record is stored on the root scope (in call order) and on every array
 * state it touches, so patch generation can suppress positional diffs for
 * those arrays and the final patch assembly can emit the direct `move` ops.
 */
export interface MoveRecord {
	id: number
	/** Root-relative path of the source array (without the start index). */
	fromPath: PatchPath
	/** Root-relative path of the target array (without the insertion index). */
	toPath: PatchPath
	fromIndex: number
	count: number
	toIndex: number
	/** Forward patch, with indices in pre-move coordinates. */
	forward: Patch
	/** Inverse patch, expressed in coordinates of the post-forward state. */
	inverse: Patch
	srcState: ProxyArrayState
	dstState: ProxyArrayState
}

export type MovePlugin = {
	/** Whether `prop` is the draft auxiliary move API (e.g. `"move"`). */
	isMoveApi: (prop: PropertyKey) => boolean
	/** Creates the function returned by the proxy get trap for the move API. */
	createMoveInterceptor: (state: ImmerState, prop: string) => (...args: any[]) => any
	/** Applies a single `move` patch to a root draft, validating before mutation. */
	applyMovePatch: (rootDraft: any, patch: Patch) => void
	/** Whether the array state has move records that supersede positional diffs. */
	hasMoveOps: (state: ImmerState) => boolean
}

/** Plugin utilities */
const plugins: {
	Patches?: PatchesPlugin
	MapSet?: MapSetPlugin
	ArrayMethods?: ArrayMethodsPlugin
	Move?: MovePlugin
} = {}

type Plugins = typeof plugins

export function getPlugin<K extends keyof Plugins>(
	pluginKey: K
): Exclude<Plugins[K], undefined> {
	const plugin = plugins[pluginKey]
	if (!plugin) {
		die(0, pluginKey)
	}
	// @ts-ignore
	return plugin
}

export let isPluginLoaded = <K extends keyof Plugins>(pluginKey: K): boolean =>
	!!plugins[pluginKey]

export let clearPlugin = <K extends keyof Plugins>(pluginKey: K): void => {
	delete plugins[pluginKey]
}

export function loadPlugin<K extends keyof Plugins>(
	pluginKey: K,
	implementation: Plugins[K]
): void {
	if (!plugins[pluginKey]) plugins[pluginKey] = implementation
}
/** Map / Set plugin */

export interface MapState extends ImmerBaseState {
	type_: ArchType.Map
	copy_: AnyMap | undefined
	base_: AnyMap
	revoked_: boolean
	draft_: Drafted<AnyMap, MapState>
}

export interface SetState extends ImmerBaseState {
	type_: ArchType.Set
	copy_: AnySet | undefined
	base_: AnySet
	drafts_: Map<any, Drafted> // maps the original value to the draft value in the new set
	revoked_: boolean
	draft_: Drafted<AnySet, SetState>
}

/** Patches plugin */

export type PatchPath = (string | number)[]
