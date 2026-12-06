import { ChoiceFull } from '../interfaces/choice-full';
import { TreeCheckState, TreeConfig, TreeInputNode } from '../interfaces/tree';
/**
 * Normalized tree node. The model owns presentation state (expansion and the
 * active search query) and hierarchy. The user leaf selection set lives in the
 * Choices store (each leaf is linked to a {@link ChoiceFull}); the native select
 * submits the linked options. Keeping these three concerns separate means
 * collapsing or filtering never mutates the selected leaf set.
 */
export interface TreeNode {
    /** Per-model incrementing id used for the DOM id / aria-activedescendant. */
    uid: number;
    /** Stable `nodeId` normalized to a string (unique across the tree). */
    nodeId: string;
    rawNodeId: string | number;
    label: string;
    depth: number;
    parent: TreeNode | null;
    children: TreeNode[];
    isBranch: boolean;
    isLeaf: boolean;
    /** Submission value for leaves (compared through the configured valueComparer). */
    value: string | number | undefined;
    /** Own `disabled` flag from the input data. */
    disabled: boolean;
    /** Disabled when the node itself or any ancestor is disabled. */
    effectiveDisabled: boolean;
    /** Initial selection requested by the input data (used by form reset). */
    initialSelected: boolean;
    /** Root-to-self path (includes the node). */
    path: TreeNode[];
    /** Labels of the root-to-parent chain, used for path rendering/search. */
    ancestorLabels: string[];
    /** All leaf descendants (branches only). */
    descendantLeaves: TreeNode[];
    /** Linked store choice for leaf nodes. */
    choice: ChoiceFull | null;
    /** Cached rendered row element. */
    rowEl?: HTMLElement;
}
export interface TreeSearchResult {
    rows: TreeNode[];
    matchCount: number;
}
/**
 * Builds and queries the hierarchical tree. No DOM or store access here so the
 * selection semantics (bulk toggle targets, tri-state, filtered behaviour) can
 * be unit tested in isolation.
 */
export declare class TreeModel {
    static fromConfig(input: TreeConfig | TreeInputNode[] | null | undefined): TreeModel | null;
    readonly roots: TreeNode[];
    readonly nodesById: Map<string, TreeNode>;
    readonly leaves: TreeNode[];
    readonly branches: TreeNode[];
    /** Leaf ChoiceFull objects to feed into the Choices store. */
    readonly leafChoices: ChoiceFull[];
    /** Expanded branch node ids in the unfiltered tree. */
    readonly expandedIds: Set<string>;
    readonly expandAll: boolean;
    readonly defaultExpandDepth: number;
    private query;
    private uidCounter;
    constructor(config: TreeConfig);
    get isSearching(): boolean;
    get queryValue(): string;
    getNodeById(nodeId: string | null | undefined): TreeNode | null;
    isExpanded(node: TreeNode): boolean;
    expand(node: TreeNode): void;
    collapse(node: TreeNode): void;
    toggleExpanded(node: TreeNode): void;
    expandAllBranches(): void;
    collapseAllBranches(): void;
    setQuery(value: string): TreeSearchResult;
    clearQuery(): TreeSearchResult;
    /**
     * The flat list of rows currently rendered in DOM order:
     * - unfiltered: depth-first walk honouring expansion state;
     * - filtered: matched nodes plus their ancestor chain (and descendants of a
     *   matched branch), all revealed branches shown expanded with their path.
     */
    getVisibleRows(): TreeNode[];
    /**
     * Leaves that a branch action acts on in the current presentation context:
     * every selectable descendant leaf in the full tree, or only the currently
     * matching/visible leaves while a search filter is active. Disabled leaves
     * (including those under a disabled branch) are never bulk targets.
     */
    getToggleTargets(node: TreeNode): TreeNode[];
    /** Tri-state of a branch/leaf over its current bulk-toggle targets. */
    getCheckState(node: TreeNode): TreeCheckState;
    private countMatchedLeaves;
    private collectExpandedRows;
    private collectSearchRows;
    private buildNode;
}
