import { ChoiceFull } from '../interfaces/choice-full';
import { TreeCheckState, TreeConfig, TreeInputNode } from '../interfaces/tree';
import { InputChoice } from '../interfaces/input-choice';
import { mapInputToChoice } from '../lib/choice-input';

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

const normalizeQuery = (value: string): string => value.trim().toLowerCase();

const isDescendantOrSelf = (ancestor: TreeNode, candidate: TreeNode): boolean =>
  candidate.path.indexOf(ancestor) !== -1;

const nodeMatchesQuery = (node: TreeNode, q: string): boolean => {
  if (node.label.toLowerCase().includes(q)) {
    return true;
  }

  if (node.value !== undefined && String(node.value).toLowerCase().includes(q)) {
    return true;
  }

  return node.ancestorLabels.some((label) => label.toLowerCase().includes(q));
};

const collectLeafDescendants = (node: TreeNode): TreeNode[] => {
  const leaves: TreeNode[] = [];

  const walk = (current: TreeNode): void => {
    current.children.forEach((child) => {
      if (child.isLeaf) {
        leaves.push(child);
      } else {
        walk(child);
      }
    });
  };

  walk(node);

  return leaves;
};

/**
 * Builds and queries the hierarchical tree. No DOM or store access here so the
 * selection semantics (bulk toggle targets, tri-state, filtered behaviour) can
 * be unit tested in isolation.
 */
export class TreeModel {
  static fromConfig(input: TreeConfig | TreeInputNode[] | null | undefined): TreeModel | null {
    if (!input) {
      return null;
    }

    const config: TreeConfig = Array.isArray(input) ? { nodes: input } : input;
    if (!config || !Array.isArray(config.nodes)) {
      return null;
    }

    return new TreeModel(config);
  }

  readonly roots: TreeNode[] = [];

  readonly nodesById = new Map<string, TreeNode>();

  readonly leaves: TreeNode[] = [];

  readonly branches: TreeNode[] = [];

  /** Leaf ChoiceFull objects to feed into the Choices store. */
  readonly leafChoices: ChoiceFull[] = [];

  /** Expanded branch node ids in the unfiltered tree. */
  readonly expandedIds = new Set<string>();

  readonly expandAll: boolean;

  readonly defaultExpandDepth: number;

  private query = '';

  private uidCounter = 0;

  constructor(config: TreeConfig) {
    this.expandAll = config.expandAll === true;
    this.defaultExpandDepth =
      typeof config.defaultExpandDepth === 'number' && config.defaultExpandDepth >= 0 ? config.defaultExpandDepth : 1;

    (config.nodes || []).forEach((node) => {
      this.roots.push(this.buildNode(node, null, 0));
    });

    if (this.expandAll) {
      this.branches.forEach((branch) => this.expandedIds.add(branch.nodeId));
    } else {
      this.branches.forEach((branch) => {
        if (branch.depth < this.defaultExpandDepth) {
          this.expandedIds.add(branch.nodeId);
        }
      });
    }
  }

  get isSearching(): boolean {
    return normalizeQuery(this.query).length > 0;
  }

  get queryValue(): string {
    return this.query;
  }

  getNodeById(nodeId: string | null | undefined): TreeNode | null {
    if (nodeId === null || nodeId === undefined) {
      return null;
    }

    return this.nodesById.get(String(nodeId)) ?? null;
  }

  isExpanded(node: TreeNode): boolean {
    // While searching every revealed branch is rendered open so paths are visible.
    if (this.isSearching) {
      return true;
    }

    return this.expandedIds.has(node.nodeId);
  }

  expand(node: TreeNode): void {
    if (node.isBranch) {
      this.expandedIds.add(node.nodeId);
    }
  }

  collapse(node: TreeNode): void {
    this.expandedIds.delete(node.nodeId);
  }

  toggleExpanded(node: TreeNode): void {
    if (!node.isBranch) {
      return;
    }

    if (this.expandedIds.has(node.nodeId)) {
      this.collapse(node);
    } else {
      this.expand(node);
    }
  }

  expandAllBranches(): void {
    this.branches.forEach((branch) => this.expandedIds.add(branch.nodeId));
  }

  collapseAllBranches(): void {
    this.expandedIds.clear();
  }

  setQuery(value: string): TreeSearchResult {
    this.query = value || '';
    const rows = this.getVisibleRows();

    return {
      rows,
      matchCount: this.countMatchedLeaves(),
    };
  }

  clearQuery(): TreeSearchResult {
    this.query = '';

    return {
      rows: this.getVisibleRows(),
      matchCount: 0,
    };
  }

  /**
   * The flat list of rows currently rendered in DOM order:
   * - unfiltered: depth-first walk honouring expansion state;
   * - filtered: matched nodes plus their ancestor chain (and descendants of a
   *   matched branch), all revealed branches shown expanded with their path.
   */
  getVisibleRows(): TreeNode[] {
    if (!this.isSearching) {
      return this.collectExpandedRows(this.roots);
    }

    return this.collectSearchRows();
  }

  /**
   * Leaves that a branch action acts on in the current presentation context:
   * every selectable descendant leaf in the full tree, or only the currently
   * matching/visible leaves while a search filter is active. Disabled leaves
   * (including those under a disabled branch) are never bulk targets.
   */
  getToggleTargets(node: TreeNode): TreeNode[] {
    if (node.isLeaf) {
      return node.effectiveDisabled ? [] : [node];
    }

    const pool = this.isSearching
      ? this.getVisibleRows().filter((row) => row.isLeaf && isDescendantOrSelf(node, row))
      : node.descendantLeaves;

    return pool.filter((leaf) => !leaf.effectiveDisabled);
  }

  /** Tri-state of a branch/leaf over its current bulk-toggle targets. */
  getCheckState(node: TreeNode): TreeCheckState {
    if (node.isLeaf) {
      if (node.effectiveDisabled) {
        return 'unchecked';
      }

      return node.choice?.selected ? 'checked' : 'unchecked';
    }

    const targets = this.getToggleTargets(node);
    if (!targets.length) {
      return 'unchecked';
    }

    const selectedCount = targets.filter((leaf) => leaf.choice?.selected).length;
    if (selectedCount === 0) {
      return 'unchecked';
    }

    return selectedCount === targets.length ? 'checked' : 'mixed';
  }

  private countMatchedLeaves(): number {
    const q = normalizeQuery(this.query);
    if (!q) {
      return 0;
    }

    return this.leaves.filter((leaf) => nodeMatchesQuery(leaf, q)).length;
  }

  private collectExpandedRows(nodes: TreeNode[]): TreeNode[] {
    const rows: TreeNode[] = [];

    nodes.forEach((node) => {
      rows.push(node);
      if (node.isBranch && this.expandedIds.has(node.nodeId)) {
        rows.push(...this.collectExpandedRows(node.children));
      }
    });

    return rows;
  }

  private collectSearchRows(): TreeNode[] {
    const q = normalizeQuery(this.query);
    const revealIds = new Set<string>();

    const markReveal = (node: TreeNode): void => {
      node.path.forEach((pathNode) => revealIds.add(pathNode.nodeId));
    };

    const collectDescendants = (node: TreeNode): void => {
      node.children.forEach((child) => {
        revealIds.add(child.nodeId);
        if (child.isBranch) {
          collectDescendants(child);
        }
      });
    };

    const walk = (node: TreeNode): void => {
      if (nodeMatchesQuery(node, q)) {
        markReveal(node);
        if (node.isBranch) {
          // A matched branch reveals its whole subtree as matching results.
          collectDescendants(node);
        }
      }

      node.children.forEach(walk);
    };

    this.roots.forEach(walk);

    const rows: TreeNode[] = [];
    const walkVisible = (nodes: TreeNode[]): void => {
      nodes.forEach((node) => {
        if (!revealIds.has(node.nodeId)) {
          return;
        }

        rows.push(node);
        walkVisible(node.children);
      });
    };

    walkVisible(this.roots);

    return rows;
  }

  private buildNode(raw: TreeInputNode, parent: TreeNode | null, depth: number): TreeNode {
    this.uidCounter += 1;
    const uid = this.uidCounter;
    const rawNodeId = raw.nodeId ?? uid;
    const nodeId = String(rawNodeId);

    if (this.nodesById.has(nodeId)) {
      // The contract guarantees nodeId uniqueness; warn rather than silently
      // colliding so integrators can fix their data.
      // eslint-disable-next-line no-console
      console.warn(`Choices tree: duplicate nodeId "${nodeId}" detected; nodeIds must be unique.`);
    }

    const isBranch = Array.isArray(raw.children);
    const ownDisabled = raw.disabled === true;
    const effectiveDisabled = ownDisabled || (parent?.effectiveDisabled ?? false);
    const label = typeof raw.label === 'string' ? raw.label : String(raw.label ?? '');

    const node: TreeNode = {
      uid,
      nodeId,
      rawNodeId,
      label,
      depth,
      parent,
      children: [],
      isBranch,
      isLeaf: !isBranch,
      value: raw.value,
      disabled: ownDisabled,
      effectiveDisabled,
      initialSelected: raw.selected === true,
      path: [],
      ancestorLabels: [],
      descendantLeaves: [],
      choice: null,
    };

    node.path = parent ? [...parent.path, node] : [node];
    node.ancestorLabels = parent ? [...parent.ancestorLabels, parent.label] : [];

    this.nodesById.set(nodeId, node);

    if (isBranch) {
      this.branches.push(node);
      node.children = (raw.children || []).map((child) => this.buildNode(child, node, depth + 1));
      node.descendantLeaves = collectLeafDescendants(node);
    } else {
      this.leaves.push(node);
      const choice = mapInputToChoice<InputChoice>(
        {
          value: raw.value as InputChoice['value'],
          label,
          disabled: effectiveDisabled,
          selected: node.initialSelected,
        },
        false,
      );
      node.choice = choice;
      this.leafChoices.push(choice);
    }

    return node;
  }
}
