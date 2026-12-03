import { TreeBranchNode, TreeCheckState, TreeConfig, TreeDataNode, TreeLeafNode, TreeOptions, TreeSearchResult, TreeNode, TreeVisibleRow } from './types';
/**
 * Normalise the `tree` config option into `{ data, defaultExpanded }`.
 * Accepts either a raw node array or a `TreeOptions` object.
 */
export declare const normalizeTreeConfig: (config: TreeConfig | null | undefined) => TreeOptions | null;
/**
 * Pure tree model: parses the supplied node tree, derives effective disabled
 * state and tri-state selection states, and produces the flattened list of
 * currently visible rows for rendering and keyboard traversal.
 *
 * The model owns presentation state (expansion + search query) only. The
 * authoritative user leaf selection lives in the Choices store items and is
 * passed in through the `isSelected` predicate when rows are computed.
 */
export declare class TreeModel {
    readonly data: TreeDataNode[];
    readonly defaultExpanded: TreeOptions['defaultExpanded'];
    readonly roots: TreeNode[];
    readonly leaves: TreeLeafNode[];
    readonly branches: TreeBranchNode[];
    private readonly nodesByKey;
    private readonly expandedKeys;
    private query;
    private matchedLeafKeys;
    constructor(data: TreeDataNode[], defaultExpanded?: TreeOptions['defaultExpanded']);
    /** Current search query (trimmed/lower-cased normalised form). */
    get searchQuery(): string;
    get isSearching(): boolean;
    /** Leaf keys matching the active search (empty when not searching). */
    get matchedKeys(): ReadonlySet<string>;
    getNode(key: string): TreeNode | undefined;
    getBranch(key: string): TreeBranchNode | undefined;
    getLeaf(key: string): TreeLeafNode | undefined;
    isExpanded(key: string): boolean;
    setExpanded(key: string, expanded: boolean): void;
    toggleExpanded(key: string): boolean;
    expandAll(): void;
    collapseAll(): void;
    /** Reset presentation state: clear search and restore default expansion. */
    resetView(): void;
    /**
     * Apply a search query. Matching is performed against leaf labels, values,
     * node ids and the full ancestor path so that searching a branch name
     * surfaces every leaf beneath it with its path.
     */
    setQuery(rawQuery: string): TreeSearchResult;
    clearQuery(): TreeSearchResult;
    /**
     * Leaf keys that toggling a branch checkbox should affect in the current
     * view: all selectable descendant leaves in the full tree, or only the
     * currently matching selectable leaves while searching.
     */
    branchToggleTargets(branchKey: string): TreeLeafNode[];
    /** Tri-state check state for a branch given the selected leaf keys. */
    branchCheckState(branch: TreeBranchNode, isSelected: (key: string) => boolean, scope?: 'full' | 'filtered'): TreeCheckState;
    /**
     * Flatten the tree into the rows that should be rendered, in document
     * order. In full mode collapsed branches hide their descendants; in
     * search mode every matched leaf is shown together with its ancestor
     * branches and the leaf's full path labels.
     */
    visibleRows(isSelected: (key: string) => boolean): TreeVisibleRow[];
    private build;
    private applyDefaultExpansion;
    private appendFullRows;
    private appendFilteredRows;
    private toRow;
}
