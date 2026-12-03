import {
  TreeBranchNode,
  TreeCheckState,
  TreeConfig,
  TreeDataNode,
  TreeLeafNode,
  TreeOptions,
  TreeSearchResult,
  TreeNode,
  TreeVisibleRow,
} from './types';

/**
 * Normalise the `tree` config option into `{ data, defaultExpanded }`.
 * Accepts either a raw node array or a `TreeOptions` object.
 */
export const normalizeTreeConfig = (config: TreeConfig | null | undefined): TreeOptions | null => {
  if (!config) {
    return null;
  }

  if (Array.isArray(config)) {
    return { data: config, defaultExpanded: true };
  }

  if (config && Array.isArray(config.data)) {
    return {
      data: config.data,
      defaultExpanded: config.defaultExpanded ?? true,
    };
  }

  return null;
};

const normaliseQuery = (value: string): string => value.trim().replace(/\s+/g, ' ').toLowerCase();

const matchesText = (haystack: string, query: string): boolean => haystack.toLowerCase().includes(query);

const ancestorChainOf = (branch: TreeBranchNode): TreeBranchNode[] => {
  const chain: TreeBranchNode[] = [];
  let current: TreeBranchNode | null = branch;
  while (current) {
    chain.unshift(current);
    current = current.parent;
  }

  return chain;
};

/**
 * Pure tree model: parses the supplied node tree, derives effective disabled
 * state and tri-state selection states, and produces the flattened list of
 * currently visible rows for rendering and keyboard traversal.
 *
 * The model owns presentation state (expansion + search query) only. The
 * authoritative user leaf selection lives in the Choices store items and is
 * passed in through the `isSelected` predicate when rows are computed.
 */
export class TreeModel {
  readonly data: TreeDataNode[];

  readonly defaultExpanded: TreeOptions['defaultExpanded'];

  readonly roots: TreeNode[] = [];

  readonly leaves: TreeLeafNode[] = [];

  readonly branches: TreeBranchNode[] = [];

  private readonly nodesByKey = new Map<string, TreeNode>();

  private readonly expandedKeys = new Set<string>();

  private query = '';

  private matchedLeafKeys = new Set<string>();

  constructor(data: TreeDataNode[], defaultExpanded: TreeOptions['defaultExpanded'] = true) {
    this.data = data;
    this.defaultExpanded = defaultExpanded;
    this.build();
    this.applyDefaultExpansion();
  }

  /** Current search query (trimmed/lower-cased normalised form). */
  get searchQuery(): string {
    return this.query;
  }

  get isSearching(): boolean {
    return this.query.length > 0;
  }

  /** Leaf keys matching the active search (empty when not searching). */
  get matchedKeys(): ReadonlySet<string> {
    return this.matchedLeafKeys;
  }

  getNode(key: string): TreeNode | undefined {
    return this.nodesByKey.get(key);
  }

  getBranch(key: string): TreeBranchNode | undefined {
    const node = this.nodesByKey.get(key);

    return node && node.kind === 'branch' ? node : undefined;
  }

  getLeaf(key: string): TreeLeafNode | undefined {
    const node = this.nodesByKey.get(key);

    return node && node.kind === 'leaf' ? node : undefined;
  }

  isExpanded(key: string): boolean {
    return this.expandedKeys.has(key);
  }

  setExpanded(key: string, expanded: boolean): void {
    const branch = this.getBranch(key);
    if (!branch) {
      return;
    }

    branch.expanded = expanded;
    if (expanded) {
      this.expandedKeys.add(key);
    } else {
      this.expandedKeys.delete(key);
    }
  }

  toggleExpanded(key: string): boolean {
    const branch = this.getBranch(key);
    if (!branch) {
      return false;
    }

    this.setExpanded(key, !branch.expanded);

    return branch.expanded;
  }

  expandAll(): void {
    this.branches.forEach((branch) => this.setExpanded(branch.key, true));
  }

  collapseAll(): void {
    this.branches.forEach((branch) => this.setExpanded(branch.key, false));
  }

  /** Reset presentation state: clear search and restore default expansion. */
  resetView(): void {
    this.query = '';
    this.matchedLeafKeys = new Set<string>();
    this.expandedKeys.clear();
    this.branches.forEach((branch) => {
      branch.expanded = false;
    });
    this.applyDefaultExpansion();
  }

  /**
   * Apply a search query. Matching is performed against leaf labels, values,
   * node ids and the full ancestor path so that searching a branch name
   * surfaces every leaf beneath it with its path.
   */
  setQuery(rawQuery: string): TreeSearchResult {
    const query = normaliseQuery(rawQuery);
    this.query = query;
    this.matchedLeafKeys = new Set<string>();

    if (!query) {
      return { query: '', matchedLeafKeys: this.matchedLeafKeys, count: 0 };
    }

    this.leaves.forEach((leaf) => {
      const pathText = leaf.pathLabels.join(' / ');
      const matched =
        matchesText(leaf.label, query) ||
        matchesText(leaf.value, query) ||
        matchesText(String(leaf.nodeId), query) ||
        (pathText.length > 0 && matchesText(pathText, query));

      if (matched) {
        this.matchedLeafKeys.add(leaf.key);
      }
    });

    return { query, matchedLeafKeys: this.matchedLeafKeys, count: this.matchedLeafKeys.size };
  }

  clearQuery(): TreeSearchResult {
    return this.setQuery('');
  }

  /**
   * Leaf keys that toggling a branch checkbox should affect in the current
   * view: all selectable descendant leaves in the full tree, or only the
   * currently matching selectable leaves while searching.
   */
  branchToggleTargets(branchKey: string): TreeLeafNode[] {
    const branch = this.getBranch(branchKey);
    if (!branch) {
      return [];
    }

    return branch.selectableLeafKeys
      .map((key) => this.getLeaf(key))
      .filter((leaf): leaf is TreeLeafNode => !!leaf)
      .filter((leaf) => !this.isSearching || this.matchedLeafKeys.has(leaf.key));
  }

  /** Tri-state check state for a branch given the selected leaf keys. */
  branchCheckState(
    branch: TreeBranchNode,
    isSelected: (key: string) => boolean,
    scope: 'full' | 'filtered' = this.isSearching ? 'filtered' : 'full',
  ): TreeCheckState {
    const candidateKeys =
      scope === 'filtered'
        ? branch.selectableLeafKeys.filter((key) => this.matchedLeafKeys.has(key))
        : branch.selectableLeafKeys;

    if (candidateKeys.length === 0) {
      return 'unchecked';
    }

    const selectedCount = candidateKeys.reduce((count, key) => (isSelected(key) ? count + 1 : count), 0);

    if (selectedCount === 0) {
      return 'unchecked';
    }

    return selectedCount === candidateKeys.length ? 'checked' : 'mixed';
  }

  /**
   * Flatten the tree into the rows that should be rendered, in document
   * order. In full mode collapsed branches hide their descendants; in
   * search mode every matched leaf is shown together with its ancestor
   * branches and the leaf's full path labels.
   */
  visibleRows(isSelected: (key: string) => boolean): TreeVisibleRow[] {
    const rows: TreeVisibleRow[] = [];

    if (this.isSearching) {
      this.roots.forEach((node) => this.appendFilteredRows(node, rows, isSelected));
    } else {
      this.roots.forEach((node) => this.appendFullRows(node, rows, isSelected));
    }

    return rows;
  }

  private build(): void {
    const register = (node: TreeNode): void => {
      if (this.nodesByKey.has(node.key)) {
        throw new TypeError(`Tree nodeId must be unique across the tree, duplicate nodeId: ${node.key}`);
      }
      this.nodesByKey.set(node.key, node);
    };

    const parseNode = (
      data: TreeDataNode,
      depth: number,
      parent: TreeBranchNode | null,
      ancestorDisabled: boolean,
    ): TreeNode => {
      const key = String(data.nodeId);
      const ownDisabled = !!data.disabled;
      const effectiveDisabled = ancestorDisabled || ownDisabled;
      const hasChildren = Array.isArray(data.children) && data.children.length > 0;

      if (!hasChildren) {
        const leaf: TreeLeafNode = {
          kind: 'leaf',
          key,
          nodeId: data.nodeId,
          value: data.value !== undefined && data.value !== null ? String(data.value) : key,
          label: data.label ?? '',
          depth,
          disabled: effectiveDisabled,
          ownDisabled,
          path: parent ? ancestorChainOf(parent) : [],
          pathLabels: parent ? ancestorChainOf(parent).map((branch) => branch.label) : [],
          initiallySelected: !!data.selected,
        };

        register(leaf);
        this.leaves.push(leaf);

        return leaf;
      }

      const branch: TreeBranchNode = {
        kind: 'branch',
        key,
        nodeId: data.nodeId,
        label: data.label ?? '',
        depth,
        disabled: effectiveDisabled,
        ownDisabled,
        parent,
        children: [],
        leafKeys: [],
        selectableLeafKeys: [],
        expanded: false,
      };

      register(branch);
      this.branches.push(branch);

      branch.children = (data.children || []).map((child) => parseNode(child, depth + 1, branch, effectiveDisabled));

      const collectLeaves = (node: TreeNode): void => {
        if (node.kind === 'leaf') {
          branch.leafKeys.push(node.key);
          if (!node.disabled) {
            branch.selectableLeafKeys.push(node.key);
          }

          return;
        }

        node.children.forEach(collectLeaves);
      };

      branch.children.forEach(collectLeaves);

      return branch;
    };

    this.data.forEach((node) => {
      this.roots.push(parseNode(node, 0, null, false));
    });
  }

  private applyDefaultExpansion(): void {
    const { defaultExpanded } = this;

    if (defaultExpanded === false) {
      return;
    }

    if (defaultExpanded === 'all' || defaultExpanded === true || defaultExpanded === undefined) {
      this.branches.forEach((branch) => {
        branch.expanded = true;
        this.expandedKeys.add(branch.key);
      });

      return;
    }

    if (Array.isArray(defaultExpanded)) {
      const wanted = new Set(defaultExpanded.map((id) => String(id)));
      wanted.forEach((key) => {
        const node = this.nodesByKey.get(key);
        if (!node) {
          return;
        }

        // Expand the listed branch (and its ancestors), or the ancestor chain
        // of a listed leaf so the node is reachable.
        const chain: TreeBranchNode[] = node.kind === 'branch' ? ancestorChainOf(node) : node.path;
        chain.forEach((branch) => {
          branch.expanded = true;
          this.expandedKeys.add(branch.key);
        });

        if (node.kind === 'branch') {
          node.expanded = true;
          this.expandedKeys.add(node.key);
        }
      });
    }
  }

  private appendFullRows(node: TreeNode, rows: TreeVisibleRow[], isSelected: (key: string) => boolean): void {
    if (node.kind === 'leaf') {
      rows.push(this.toRow(node, isSelected, false));

      return;
    }

    const branch = node;
    rows.push(this.toRow(branch, isSelected, false));

    if (branch.expanded) {
      branch.children.forEach((child) => this.appendFullRows(child, rows, isSelected));
    }
  }

  private appendFilteredRows(node: TreeNode, rows: TreeVisibleRow[], isSelected: (key: string) => boolean): void {
    if (node.kind === 'leaf') {
      if (this.matchedLeafKeys.has(node.key)) {
        rows.push(this.toRow(node, isSelected, true));
      }

      return;
    }

    const branch = node;
    const hasMatch = branch.leafKeys.some((key) => this.matchedLeafKeys.has(key));
    if (!hasMatch) {
      return;
    }

    rows.push(this.toRow(branch, isSelected, true));
    branch.children.forEach((child) => this.appendFilteredRows(child, rows, isSelected));
  }

  private toRow(node: TreeNode, isSelected: (key: string) => boolean, matched: boolean): TreeVisibleRow {
    if (node.kind === 'leaf') {
      const leaf = node;
      const selected = isSelected(leaf.key);

      return {
        key: leaf.key,
        kind: 'leaf',
        depth: leaf.depth,
        label: leaf.label,
        pathLabels: leaf.pathLabels,
        disabled: leaf.disabled,
        hasChildren: false,
        expanded: false,
        checkState: selected ? 'checked' : 'unchecked',
        choiceId: leaf.choiceId,
        matched,
      };
    }

    const branch = node;

    return {
      key: branch.key,
      kind: 'branch',
      depth: branch.depth,
      label: branch.label,
      pathLabels: [],
      disabled: branch.disabled || branch.selectableLeafKeys.length === 0,
      hasChildren: true,
      expanded: branch.expanded,
      checkState: this.branchCheckState(branch, isSelected, matched ? 'filtered' : 'full'),
      matched,
    };
  }
}
