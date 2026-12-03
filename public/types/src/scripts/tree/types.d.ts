/**
 * Types for the optional tree multi-select mode.
 *
 * The tree is a separate presentation model on top of the flat choice/store
 * model: branches only describe hierarchy and never submit a value, while
 * leaves are the only nodes that map to a selectable (and submittable)
 * choice. `nodeId` is the stable identity of every node and must be unique
 * across the whole tree; `value` is only used for leaf submission and is
 * compared with the configured `valueComparer`.
 */
/**
 * A node as supplied by the caller.
 *
 * - Nodes with a non-empty `children` array are branches (they have no `value`).
 * - Nodes without `children` are leaves and carry the submitted `value`.
 */
export interface TreeDataNode {
    /** Stable, unique identifier across the entire tree. */
    nodeId: string | number;
    /** Visible label (plain text unless `allowHTML` is enabled). */
    label: string;
    /** Child nodes. When present (and non-empty) the node is a branch. */
    children?: TreeDataNode[];
    /** Disabled nodes cannot be interacted with; a disabled branch disables its whole subtree. */
    disabled?: boolean;
    /** Submission value for leaf nodes. */
    value?: string | number;
    /** Initial selected state for leaf nodes. */
    selected?: boolean;
    /** Arbitrary custom data carried through to the rendered node. */
    customProperties?: Record<string, any> | string;
    [key: string]: unknown;
}
/** Normalised tree configuration accepted by the `tree` option. */
export interface TreeOptions {
    /** The tree data. */
    data: TreeDataNode[];
    /**
     * Initial expansion state of branches.
     * `true`/`'all'` expands every branch (default), `false` collapses all
     * branches, or an array of `nodeId`s expands exactly those branches
     * (their ancestor chains are expanded as well).
     */
    defaultExpanded?: boolean | 'all' | Array<string | number>;
}
/** The `tree` config option: either a raw node array or a {@link TreeOptions} object. */
export type TreeConfig = TreeDataNode[] | TreeOptions;
export type TreeNodeKind = 'branch' | 'leaf';
export type TreeCheckState = 'checked' | 'mixed' | 'unchecked';
/** A parsed leaf node (the only kind that submits a value). */
export interface TreeLeafNode {
    kind: 'leaf';
    /** Stringified `nodeId`, used as the internal key. */
    key: string;
    /** The original stable node id. */
    nodeId: string | number;
    /** Submission value as a string (compared via `valueComparer`). */
    value: string;
    /** Raw label text. */
    label: string;
    /** Depth relative to the root (root nodes are depth 0). */
    depth: number;
    /** Effective disabled state (own flag or any disabled ancestor). */
    disabled: boolean;
    /** The node's own `disabled` flag. */
    ownDisabled: boolean;
    /** Ancestor branches from the root down to (but excluding) the leaf's parent. */
    path: TreeBranchNode[];
    /** Labels of {@link path}, used for the full ancestor path in search results. */
    pathLabels: string[];
    /** Initial selected flag from the supplied data. */
    initiallySelected: boolean;
    /** Linked `ChoiceFull.id` once the leaf has been registered with the store. */
    choiceId?: number;
}
/** A parsed branch node (hierarchy only, never submitted). */
export interface TreeBranchNode {
    kind: 'branch';
    key: string;
    nodeId: string | number;
    label: string;
    depth: number;
    /** Effective disabled state (own flag or any disabled ancestor). */
    disabled: boolean;
    /** The node's own `disabled` flag. */
    ownDisabled: boolean;
    parent: TreeBranchNode | null;
    /** Ordered children (branches and leaves). */
    children: TreeNode[];
    /** All descendant leaf keys in document order (full tree, ignores search). */
    leafKeys: string[];
    /** Descendant leaf keys that are not effectively disabled (batch-able). */
    selectableLeafKeys: string[];
    /** Current presentation expansion state. */
    expanded: boolean;
}
export type TreeNode = TreeBranchNode | TreeLeafNode;
/** A single row in the flattened, currently visible tree. */
export interface TreeVisibleRow {
    /** Stable row key (the node's stringified `nodeId`). */
    key: string;
    kind: TreeNodeKind;
    depth: number;
    label: string;
    /** Full ancestor path labels (populated for leaves, especially in search mode). */
    pathLabels: string[];
    /** Effective disabled state. */
    disabled: boolean;
    /** Whether the row is a branch that can be expanded/collapsed. */
    hasChildren: boolean;
    /** Current expansion state (branches only). */
    expanded: boolean;
    /** Derived tri-state selection state. */
    checkState: TreeCheckState;
    /** Linked store choice id for leaf rows. */
    choiceId?: number;
    /** Stable DOM element id assigned by the Choices instance. */
    elementId?: string;
    /** Whether this row is part of the active search result set. */
    matched: boolean;
}
/** Result of a tree search. */
export interface TreeSearchResult {
    query: string;
    /** Leaf keys that match the query. */
    matchedLeafKeys: Set<string>;
    /** Number of matching leaves. */
    count: number;
}
