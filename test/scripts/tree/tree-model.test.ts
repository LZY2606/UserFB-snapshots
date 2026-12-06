import { describe, expect, it } from 'vitest';
import { TreeModel } from '../../../src/scripts/tree/tree-model';
import { TreeInputNode } from '../../../src/scripts/interfaces/tree';

const fixture: TreeInputNode[] = [
  {
    nodeId: 'na',
    label: 'North America',
    children: [
      {
        nodeId: 'us',
        label: 'United States',
        children: [
          { nodeId: 'spf-il', label: 'Springfield', value: 'springfield-il' },
          { nodeId: 'spf-or', label: 'Springfield', value: 'springfield-or' },
          { nodeId: 'chi', label: 'Chicago', value: 'chicago', selected: true },
        ],
      },
      {
        nodeId: 'ca',
        label: 'Canada',
        children: [{ nodeId: 'tor', label: 'Toronto', value: 'toronto' }],
      },
    ],
  },
  {
    nodeId: 'eu',
    label: 'Europe',
    children: [
      {
        nodeId: 'de',
        label: 'Germany',
        children: [
          { nodeId: 'ber', label: 'Berlin', value: 'berlin', selected: true },
          { nodeId: 'mun', label: 'Munich', value: 'munich', disabled: true },
        ],
      },
    ],
  },
  {
    nodeId: 'archive',
    label: 'Archive',
    disabled: true,
    children: [
      {
        nodeId: 'archive-legacy',
        label: 'Legacy',
        children: [{ nodeId: 'old-a', label: 'Old A', value: 'old-a' }],
      },
    ],
  },
];

describe('TreeModel', () => {
  describe('parsing', () => {
    it('builds a normalized three-level tree with stable node ids', () => {
      const model = new TreeModel({ nodes: fixture, expandAll: true });

      expect(model.roots.map((n) => n.nodeId)).toEqual(['na', 'eu', 'archive']);
      expect(model.nodesById.size).toBe(14);
      expect(model.leaves.map((n) => n.nodeId)).toEqual(['spf-il', 'spf-or', 'chi', 'tor', 'ber', 'mun', 'old-a']);
      expect(model.branches.map((n) => n.nodeId)).toEqual(['na', 'us', 'ca', 'eu', 'de', 'archive', 'archive-legacy']);

      const chicago = model.getNodeById('chi');
      expect(chicago?.depth).toBe(2);
      expect(chicago?.parent?.nodeId).toBe('us');
      expect(chicago?.path.map((n) => n.nodeId)).toEqual(['na', 'us', 'chi']);
      expect(chicago?.ancestorLabels).toEqual(['North America', 'United States']);
      expect(chicago?.choice?.value).toBe('chicago');
      expect(chicago?.choice?.selected).toBe(true);
    });

    it('propagates disabled state through disabled branches', () => {
      const model = new TreeModel({ nodes: fixture, expandAll: true });

      const archive = model.getNodeById('archive');
      const legacy = model.getNodeById('archive-legacy');
      const oldA = model.getNodeById('old-a');
      const munich = model.getNodeById('mun');
      const berlin = model.getNodeById('ber');

      expect(archive?.effectiveDisabled).toBe(true);
      expect(legacy?.effectiveDisabled).toBe(true);
      expect(oldA?.effectiveDisabled).toBe(true);
      expect(oldA?.choice?.disabled).toBe(true);

      expect(munich?.disabled).toBe(true);
      expect(munich?.effectiveDisabled).toBe(true);
      expect(munich?.choice?.disabled).toBe(true);

      expect(berlin?.effectiveDisabled).toBe(false);
    });

    it('accepts a bare node array and applies expansion defaults', () => {
      const model = TreeModel.fromConfig(fixture)!;
      // defaultExpandDepth = 1: root branches (depth 0) expanded
      expect(model.isExpanded(model.getNodeById('na')!)).toBe(true);
      // depth-1 branches are not expanded
      expect(model.isExpanded(model.getNodeById('us')!)).toBe(false);
    });

    it('returns null for empty/invalid config', () => {
      expect(TreeModel.fromConfig(null)).toBeNull();
      expect(TreeModel.fromConfig(undefined)).toBeNull();
      expect(TreeModel.fromConfig({ nodes: [] })).not.toBeNull();
    });
  });

  describe('expansion and visible rows', () => {
    it('walks only expanded branches in DOM order', () => {
      const model = new TreeModel({ nodes: fixture, defaultExpandDepth: 0 });

      expect(model.getVisibleRows().map((n) => n.nodeId)).toEqual(['na', 'eu', 'archive']);

      model.expand(model.getNodeById('na')!);
      expect(model.getVisibleRows().map((n) => n.nodeId)).toEqual(['na', 'us', 'ca', 'eu', 'archive']);

      model.expand(model.getNodeById('us')!);
      expect(model.getVisibleRows().map((n) => n.nodeId)).toEqual([
        'na',
        'us',
        'spf-il',
        'spf-or',
        'chi',
        'ca',
        'eu',
        'archive',
      ]);
    });

    it('expandAll/collapseAll toggle every branch', () => {
      const model = new TreeModel({ nodes: fixture, defaultExpandDepth: 0 });

      model.expandAllBranches();
      expect(model.getVisibleRows().length).toBe(14);

      model.collapseAllBranches();
      expect(model.getVisibleRows().map((n) => n.nodeId)).toEqual(['na', 'eu', 'archive']);
    });

    it('toggling a branch flips its expansion', () => {
      const model = new TreeModel({ nodes: fixture, defaultExpandDepth: 0 });
      const us = model.getNodeById('us')!;

      expect(model.isExpanded(us)).toBe(false);
      model.toggleExpanded(us);
      expect(model.isExpanded(us)).toBe(true);
      model.toggleExpanded(us);
      expect(model.isExpanded(us)).toBe(false);
    });
  });

  describe('search filtering', () => {
    it('reveals matching leaves with their full ancestor chain and path', () => {
      const model = new TreeModel({ nodes: fixture, defaultExpandDepth: 0 });

      const result = model.setQuery('springfield');
      expect(result.matchCount).toBe(2);
      expect(result.rows.map((n) => n.nodeId)).toEqual(['na', 'us', 'spf-il', 'spf-or']);

      const springfield = model.getNodeById('spf-il')!;
      const row = result.rows.find((n) => n.nodeId === 'spf-il')!;
      expect(row.ancestorLabels).toEqual(['North America', 'United States']);
      expect(springfield.label).toBe('Springfield');
      // all revealed branches render open while searching
      expect(model.isExpanded(model.getNodeById('us')!)).toBe(true);
    });

    it('matches by value and is case-insensitive', () => {
      const model = new TreeModel({ nodes: fixture });

      expect(model.setQuery('BERLIN').rows.map((n) => n.nodeId)).toEqual(['eu', 'de', 'ber']);
      expect(model.setQuery('chicago').matchCount).toBe(1);
      expect(model.setQuery('nope').rows).toEqual([]);
      // Whitespace is treated as no query; default expansion shows roots + depth-1 branches.
      expect(model.setQuery('  ').rows.map((n) => n.nodeId)).toEqual([
        'na',
        'us',
        'ca',
        'eu',
        'de',
        'archive',
        'archive-legacy',
      ]);
    });

    it('a matching branch reveals its whole subtree', () => {
      const model = new TreeModel({ nodes: fixture, defaultExpandDepth: 0 });

      const result = model.setQuery('Germany');
      expect(result.rows.map((n) => n.nodeId)).toEqual(['eu', 'de', 'ber', 'mun']);
    });

    it('clearing the query restores expansion-based visibility', () => {
      const model = new TreeModel({ nodes: fixture, defaultExpandDepth: 0 });
      model.setQuery('springfield');
      expect(model.isSearching).toBe(true);

      const cleared = model.clearQuery();
      expect(model.isSearching).toBe(false);
      expect(cleared.rows.map((n) => n.nodeId)).toEqual(['na', 'eu', 'archive']);
    });
  });

  describe('bulk toggle targets and tri-state', () => {
    let model: TreeModel;

    const selected = (nodeId: string): void => {
      const node = model.getNodeById(nodeId)!;
      node.choice!.selected = true;
    };

    // The shared fixture pre-selects Chicago/Berlin; strip those for clean state transitions.
    const withoutInitialSelection = (nodes: TreeInputNode[]): TreeInputNode[] =>
      nodes.map((node) => ({
        ...node,
        selected: false,
        children: node.children ? withoutInitialSelection(node.children) : undefined,
      }));

    beforeEach(() => {
      model = new TreeModel({ nodes: withoutInitialSelection(fixture), expandAll: true });
    });

    it('targets all selectable descendant leaves for a branch', () => {
      const us = model.getNodeById('us')!;
      expect(model.getToggleTargets(us).map((n) => n.nodeId)).toEqual(['spf-il', 'spf-or', 'chi']);
      // Munich is its own disabled leaf; the archive subtree is entirely disabled
      const de = model.getNodeById('de')!;
      expect(model.getToggleTargets(de).map((n) => n.nodeId)).toEqual(['ber']);
      const archive = model.getNodeById('archive')!;
      expect(model.getToggleTargets(archive)).toEqual([]);
      const legacy = model.getNodeById('archive-legacy')!;
      expect(model.getToggleTargets(legacy)).toEqual([]);
    });

    it('computes unchecked/mixed/checked from leaf selection', () => {
      const us = model.getNodeById('us')!;
      expect(model.getCheckState(us)).toBe('unchecked');

      selected('chi');
      expect(model.getCheckState(us)).toBe('mixed');
      expect(model.getCheckState(model.getNodeById('na')!)).toBe('mixed');

      selected('spf-il');
      selected('spf-or');
      expect(model.getCheckState(us)).toBe('checked');
      // Canada's Toronto is still unselected, so the North America root stays mixed.
      expect(model.getCheckState(model.getNodeById('na')!)).toBe('mixed');

      selected('tor');
      expect(model.getCheckState(model.getNodeById('na')!)).toBe('checked');
    });

    it('ignores disabled leaves when computing branch state', () => {
      const de = model.getNodeById('de')!;
      // Berlin selected; Munich disabled and never a target -> Germany is checked
      selected('ber');
      expect(model.getCheckState(de)).toBe('checked');
    });

    it('limits filtered branch targets to currently matching visible leaves', () => {
      model.setQuery('springfield');
      const us = model.getNodeById('us')!;

      expect(model.getToggleTargets(us).map((n) => n.nodeId)).toEqual(['spf-il', 'spf-or']);

      // Chicago (already selected outside the filter) is not a filtered target
      selected('chi');
      expect(model.getCheckState(us)).toBe('unchecked');
      selected('spf-il');
      expect(model.getCheckState(us)).toBe('mixed');
      selected('spf-or');
      expect(model.getCheckState(us)).toBe('checked');
    });
  });
});
