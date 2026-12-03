import { describe, expect, it } from 'vitest';
import { TreeModel, normalizeTreeConfig } from '../../../src/scripts/tree/tree-model';
import { TreeDataNode } from '../../../src/scripts/tree/types';

const buildTree = (): TreeDataNode[] => [
  {
    nodeId: 'root',
    label: 'Root',
    children: [
      {
        nodeId: 'eng',
        label: 'Engineering',
        children: [
          { nodeId: 'fe', label: 'Frontend', value: 'frontend-value' },
          { nodeId: 'be', label: 'Backend', value: 'backend-value' },
          { nodeId: 'qa', label: 'QA', value: 'qa-value', disabled: true },
        ],
      },
      {
        nodeId: 'design',
        label: 'Design',
        children: [
          { nodeId: 'web', label: 'Web Design', value: 'web-value' },
          { nodeId: 'brand', label: 'Brand Design', value: 'brand-value' },
        ],
      },
      {
        nodeId: 'legacy',
        label: 'Legacy',
        disabled: true,
        children: [
          { nodeId: 'leg1', label: 'Legacy One', value: 'legacy-one' },
          { nodeId: 'leg2', label: 'Legacy Two', value: 'legacy-two', disabled: true },
        ],
      },
    ],
  },
  {
    nodeId: 'dupes',
    label: 'Duplicates',
    children: [
      { nodeId: 'dup1', label: 'Same Label', value: 'dup-one' },
      {
        nodeId: 'dup-branch',
        label: 'Same Label',
        children: [{ nodeId: 'dup2', label: 'Same Label', value: 'dup-two' }],
      },
    ],
  },
];

describe('TreeModel', () => {
  describe('normaliseTreeConfig', () => {
    it('accepts a raw node array', () => {
      const data = buildTree();
      const config = normalizeTreeConfig(data);
      expect(config?.data).toBe(data);
      expect(config?.defaultExpanded).toBe(true);
    });

    it('accepts a TreeOptions object', () => {
      const data = buildTree();
      const config = normalizeTreeConfig({ data, defaultExpanded: false });
      expect(config?.data).toBe(data);
      expect(config?.defaultExpanded).toBe(false);
    });

    it('returns null for empty input', () => {
      expect(normalizeTreeConfig(null)).toBeNull();
      expect(normalizeTreeConfig(undefined)).toBeNull();
    });
  });

  describe('parsing', () => {
    it('indexes every leaf with its value, depth and ancestor path', () => {
      const model = new TreeModel(buildTree());

      expect(model.leaves).toHaveLength(9);
      const fe = model.getLeaf('fe');
      expect(fe?.value).toBe('frontend-value');
      expect(fe?.depth).toBe(2);
      expect(fe?.pathLabels).toEqual(['Root', 'Engineering']);
      expect(fe?.disabled).toBe(false);
    });

    it('propagates disabled state from ancestors to descendants', () => {
      const model = new TreeModel(buildTree());

      const legacy = model.getBranch('legacy');
      expect(legacy?.disabled).toBe(true);
      expect(legacy?.ownDisabled).toBe(true);

      const leg1 = model.getLeaf('leg1');
      expect(leg1?.disabled).toBe(true);
      expect(leg1?.ownDisabled).toBe(false);

      const leg2 = model.getLeaf('leg2');
      expect(leg2?.disabled).toBe(true);
      expect(leg2?.ownDisabled).toBe(true);

      // Disabled leaves are excluded from batch targets but kept in leafKeys.
      expect(legacy?.leafKeys).toEqual(['leg1', 'leg2']);
      expect(legacy?.selectableLeafKeys).toEqual([]);

      const eng = model.getBranch('eng');
      expect(eng?.selectableLeafKeys).toEqual(['fe', 'be']);
    });

    it('throws on duplicate nodeId across the whole tree', () => {
      const bad: TreeDataNode[] = [
        { nodeId: 'a', label: 'A', children: [{ nodeId: 'x', label: 'X', value: 'x' }] },
        { nodeId: 'b', label: 'B', children: [{ nodeId: 'x', label: 'X2', value: 'x2' }] },
      ];

      expect(() => new TreeModel(bad)).toThrow(TypeError);
      expect(() => new TreeModel(bad)).toThrow(/duplicate nodeId: x/);
    });

    it('supports numeric nodeIds and falls back to nodeId as value', () => {
      const model = new TreeModel([
        { nodeId: 1, label: 'One' },
        { nodeId: 2, label: 'Branch', children: [{ nodeId: 3, label: 'Three' }] },
      ]);

      expect(model.getLeaf('1')?.key).toBe('1');
      expect(model.getLeaf('1')?.value).toBe('1');
      expect(model.getLeaf('3')?.value).toBe('3');
    });

    it('keeps duplicate labels as distinct nodes', () => {
      const model = new TreeModel(buildTree());
      const sameLabelLeaves = model.leaves.filter((leaf) => leaf.label === 'Same Label');
      expect(sameLabelLeaves.map((leaf) => leaf.key).sort()).toEqual(['dup1', 'dup2']);
      expect(sameLabelLeaves.map((leaf) => leaf.value).sort()).toEqual(['dup-one', 'dup-two']);
    });
  });

  describe('expansion and visible rows', () => {
    it('expands all branches by default and renders every row', () => {
      const model = new TreeModel(buildTree());
      const rows = model.visibleRows(() => false);

      // 4 branches (root, eng, design, legacy, dupes, dup-branch = 6) + 9 leaves = 15
      expect(rows).toHaveLength(15);
      expect(rows.some((row) => row.kind === 'branch' && row.key === 'eng' && row.expanded)).toBe(true);
    });

    it('collapses all branches when defaultExpanded is false', () => {
      const model = new TreeModel(buildTree(), false);
      const rows = model.visibleRows(() => false);

      // Only root-level rows: root branch + dupes branch (their children hidden).
      expect(rows.map((row) => row.key)).toEqual(['root', 'dupes']);
    });

    it('expands an explicit nodeId list together with ancestor chains', () => {
      const model = new TreeModel(buildTree(), ['fe']);
      const rows = model.visibleRows(() => false);
      const keys = rows.map((row) => row.key);

      expect(keys).toContain('root');
      expect(keys).toContain('eng');
      expect(keys).toContain('fe');
      // The collapsed design branch row is visible but its children are hidden.
      expect(keys).toContain('design');
      expect(keys).not.toContain('web');
      expect(keys).not.toContain('brand');
    });

    it('toggles expansion and reports the new state', () => {
      const model = new TreeModel(buildTree(), false);
      expect(model.toggleExpanded('root')).toBe(true);
      expect(model.isExpanded('root')).toBe(true);

      const rows = model.visibleRows(() => false).map((row) => row.key);
      expect(rows).toContain('eng');
      // eng itself is collapsed so its leaves are hidden
      expect(rows).not.toContain('fe');

      expect(model.toggleExpanded('eng')).toBe(true);
      expect(model.visibleRows(() => false).map((row) => row.key)).toContain('fe');
    });

    it('resetView restores the default expansion and clears search', () => {
      const model = new TreeModel(buildTree(), false);
      model.setQuery('frontend');
      expect(model.isSearching).toBe(true);

      model.resetView();
      expect(model.isSearching).toBe(false);
      expect(model.visibleRows(() => false).map((row) => row.key)).toEqual(['root', 'dupes']);
    });
  });

  describe('tri-state selection', () => {
    it('computes unchecked/mixed/checked states from the selection predicate', () => {
      const model = new TreeModel(buildTree());
      const selected = new Set<string>(['fe']);
      const isSelected = (key: string): boolean => selected.has(key);

      const rows = model.visibleRows(isSelected);
      const eng = rows.find((row) => row.key === 'eng');
      expect(eng?.checkState).toBe('mixed');

      const root = rows.find((row) => row.key === 'root');
      // root's selectable leaves: fe, be, web, brand (qa/legacy disabled)
      expect(root?.checkState).toBe('mixed');

      selected.add('be');
      expect(model.visibleRows(isSelected).find((row) => row.key === 'eng')?.checkState).toBe('checked');
    });

    it('treats a branch with no selectable leaves as unchecked and disabled', () => {
      const model = new TreeModel(buildTree());
      const row = model.visibleRows(() => true).find((r) => r.key === 'legacy');
      expect(row?.checkState).toBe('unchecked');
      expect(row?.disabled).toBe(true);
    });
  });

  describe('search filtering', () => {
    it('matches a leaf label and exposes the full ancestor path on the row', () => {
      const model = new TreeModel(buildTree());
      const result = model.setQuery('frontend');

      expect(result.count).toBe(1);
      expect(result.matchedLeafKeys.has('fe')).toBe(true);

      const rows = model.visibleRows(() => false);
      const leafRow = rows.find((row) => row.key === 'fe');
      expect(leafRow?.pathLabels).toEqual(['Root', 'Engineering']);

      // Ancestor branch rows are present so the filtered tree keeps hierarchy.
      expect(rows.map((row) => row.key)).toEqual(['root', 'eng', 'fe']);
    });

    it('matches by ancestor path text and surfaces all descendant leaves', () => {
      const model = new TreeModel(buildTree());
      model.setQuery('engineering');

      const rows = model.visibleRows(() => false);
      expect(rows.some((row) => row.key === 'fe')).toBe(true);
      expect(rows.some((row) => row.key === 'be')).toBe(true);
      // disabled QA leaf is still shown (but marked disabled)
      const qa = rows.find((row) => row.key === 'qa');
      expect(qa?.disabled).toBe(true);
    });

    it('matches duplicate labels in different paths independently', () => {
      const model = new TreeModel(buildTree());
      const result = model.setQuery('same label');
      // Two leaves share the label "Same Label" (the branch node with the same
      // label is a branch and never counted as a matchable leaf).
      expect(result.count).toBe(2);
      expect([...result.matchedLeafKeys].sort()).toEqual(['dup1', 'dup2']);
    });

    it('scopes branch toggle targets to matching selectable leaves while searching', () => {
      const model = new TreeModel(buildTree());
      model.setQuery('frontend');

      // Engineering in filtered view only contains the matching fe leaf;
      // be (non-matching) and qa (disabled) are excluded.
      const targets = model.branchToggleTargets('eng').map((leaf) => leaf.key);
      expect(targets).toEqual(['fe']);

      model.clearQuery();
      const fullTargets = model.branchToggleTargets('eng').map((leaf) => leaf.key);
      expect(fullTargets).toEqual(['fe', 'be']);
    });

    it('recomputes mixed state over the full tree after clearing search', () => {
      const model = new TreeModel(buildTree());
      const selected = new Set<string>(['fe']);
      const isSelected = (key: string): boolean => selected.has(key);

      model.setQuery('frontend');
      // In filtered scope Engineering's only candidate (fe) is selected => checked.
      expect(model.visibleRows(isSelected).find((r) => r.key === 'eng')?.checkState).toBe('checked');

      model.clearQuery();
      // Full scope includes be => mixed again.
      expect(model.visibleRows(isSelected).find((r) => r.key === 'eng')?.checkState).toBe('mixed');
    });
  });
});
