/**
 * Input node for the optional tree (hierarchical) multi-select mode.
 *
 * A tree is an array of root nodes. Every node has a stable `nodeId` that must
 * be unique across the whole tree (labels may be repeated). Branch nodes carry
 * `children` and do **not** define a submission `value`; only leaf nodes (nodes
 * without a `children` array) carry the `value` that is submitted by the backing
 * `<select>` and compared through the configured `valueComparer`.
 */
export interface TreeInputNode {
    /** Stable identifier, unique across the entire tree. */
    nodeId: string | number;
    /** Visible label (may be repeated for distinct nodes). */
    label: string;
    /** Child branch/leaf nodes. When present (even empty) the node is a branch. */
    children?: TreeInputNode[];
    /** Submitted value — only used on leaf nodes. */
    value?: string | number;
    /** Whether the node is disabled. A disabled branch also blocks bulk selection of its descendants. */
    disabled?: boolean;
    /** Initial selection state for leaf nodes. */
    selected?: boolean;
}
/**
 * Configuration for {@link Options.tree}.
 */
export interface TreeConfig {
    /** The root nodes of the tree. */
    nodes: TreeInputNode[];
    /**
     * Expand branches whose depth is smaller than this value on first render.
     * `0` collapses every branch (only root nodes are visible).
     *
     * @default 1
     */
    defaultExpandDepth?: number;
    /** Expand every branch on first render. Takes precedence over `defaultExpandDepth`.
     *
     * @default false
     */
    expandAll?: boolean;
}
export type TreeCheckState = 'checked' | 'mixed' | 'unchecked';
