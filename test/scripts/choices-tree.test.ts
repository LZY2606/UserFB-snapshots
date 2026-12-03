import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import Choices from '../../src/scripts/choices';
import { EventType, KeyCodeMap, TreeConfig, TreeDataNode } from '../../src';

/**
 * Fixture covering the required scenarios:
 * - three levels (root -> branch -> leaf)
 * - duplicate labels at different paths
 * - a disabled leaf (QA) and a fully disabled subtree (Legacy)
 * - stable string nodeIds and distinct submission values
 */
const TREE_DATA: TreeDataNode[] = [
  {
    nodeId: 'root',
    label: 'Acme Corp',
    children: [
      {
        nodeId: 'engineering',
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
        label: 'Legacy Team',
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
    label: 'Duplicate Labels Group',
    children: [
      { nodeId: 'dup1', label: 'Same Label', value: 'dup-one-value' },
      {
        nodeId: 'dup-branch',
        label: 'Same Label',
        children: [{ nodeId: 'dup2', label: 'Same Label', value: 'dup-two-value' }],
      },
    ],
  },
];

const LEAF_VALUES = [
  'frontend-value',
  'backend-value',
  'qa-value',
  'web-value',
  'brand-value',
  'legacy-one',
  'legacy-two',
  'dup-one-value',
  'dup-two-value',
];

describe('Choices tree multi-select mode', () => {
  let select: HTMLSelectElement;
  let choices: Choices;
  let container: HTMLDivElement;

  const mount = (tree: TreeConfig | null = TREE_DATA, config: Record<string, unknown> = {}): Choices => {
    container = document.createElement('div');
    container.innerHTML = '<select multiple id="tree-select"></select>';
    document.body.appendChild(container);
    select = container.querySelector<HTMLSelectElement>('#tree-select') as HTMLSelectElement;

    choices = new Choices(select, {
      silent: true,
      tree,
      removeItemButton: true,
      ...config,
    } as never);

    return choices;
  };

  const treeRow = (key: string): HTMLElement => {
    const row = choices.choiceList.element.querySelector<HTMLElement>(`[data-tree-key="${key}"]`);
    if (!row) {
      throw new Error(`Tree row ${key} not found`);
    }

    return row;
  };

  const fireMouseDown = (element: HTMLElement): void => {
    element.dispatchEvent(new MouseEvent('mousedown', { bubbles: true, cancelable: true }));
  };

  const pressKey = (keyCode: number, key: string, target: EventTarget = choices.input.element): void => {
    choices._onKeyDown({ keyCode, key, preventDefault: vi.fn(), target } as unknown as KeyboardEvent);
  };

  const selectedOptionValues = (): string[] => Array.from(select.selectedOptions).map((option) => option.value);

  const getValues = (): string[] => choices.getValue(true) as string[];

  const optionSelected = (value: string): boolean =>
    select.querySelector<HTMLOptionElement>(`option[value="${value}"]`)?.selected ?? false;

  const optionDefaultSelected = (value: string): boolean =>
    select.querySelector<HTMLOptionElement>(`option[value="${value}"]`)?.defaultSelected ?? false;

  beforeEach(() => {
    document.body.innerHTML = '';
  });

  afterEach(() => {
    choices?.destroy();
    container?.remove();
  });

  describe('rendering and ARIA', () => {
    it('renders the tree with ARIA tree semantics, levels and tri-state attributes', () => {
      mount();

      expect(choices._tree).not.toBeNull();
      expect(choices.choiceList.element.getAttribute('role')).toBe('tree');
      expect(choices.choiceList.element.classList.contains('choices__tree')).toBe(true);

      const rows = choices.choiceList.element.querySelectorAll<HTMLElement>('[data-tree-node]');
      // 6 branches + 9 leaves
      expect(rows).toHaveLength(15);

      const root = treeRow('root');
      expect(root.getAttribute('role')).toBe('treeitem');
      expect(root.getAttribute('aria-level')).toBe('1');
      expect(root.getAttribute('aria-expanded')).toBe('true');
      expect(root.getAttribute('aria-checked')).toBe('false');
      expect(root.dataset.treeKind).toBe('branch');

      const fe = treeRow('fe');
      expect(fe.getAttribute('aria-level')).toBe('3'); // root(1) > engineering(2) > fe(3)
      expect(fe.getAttribute('aria-checked')).toBe('false');
      expect(fe.hasAttribute('aria-expanded')).toBe(false);
      expect(fe.querySelector('.choices__tree-path')?.textContent).toBe('Acme Corp / Engineering');

      const eng = treeRow('engineering');
      expect(eng.getAttribute('aria-level')).toBe('2');
      expect(eng.querySelector('.choices__tree-toggle')).not.toBeNull();
    });

    it('renders duplicate labels as distinct rows with distinct keys and values', () => {
      mount();

      const sameLabelRows = Array.from(
        choices.choiceList.element.querySelectorAll<HTMLElement>('[data-tree-node]'),
      ).filter((row) => row.querySelector('.choices__tree-label')?.textContent === 'Same Label');

      // Two leaves + one branch share the label "Same Label"
      expect(sameLabelRows).toHaveLength(3);
      const keys = sameLabelRows.map((row) => row.dataset.treeKey).sort();
      expect(keys).toEqual(['dup-branch', 'dup1', 'dup2']);

      const options = Array.from(select.options).map((option) => option.value);
      LEAF_VALUES.forEach((value) => expect(options).toContain(value));
      // Branch nodes never contribute submission options
      expect(options).not.toContain('root');
      expect(options).not.toContain('engineering');
      expect(options).not.toContain('legacy');
    });

    it('marks disabled leaves and disabled subtrees with aria-disabled and no selectable marker', () => {
      mount();

      const qa = treeRow('qa');
      expect(qa.getAttribute('aria-disabled')).toBe('true');
      expect(qa.classList.contains('choices__item--disabled')).toBe(true);
      expect(qa.dataset.treeSelectable).toBeUndefined();

      const legacy = treeRow('legacy');
      expect(legacy.getAttribute('aria-disabled')).toBe('true');
      expect(legacy.dataset.treeSelectable).toBeUndefined();

      const leg1 = treeRow('leg1');
      expect(leg1.getAttribute('aria-disabled')).toBe('true');
    });

    it('keeps the default flat choices interface working without a tree option', () => {
      mount(null, {
        choices: [
          { value: 'one', label: 'One' },
          { value: 'two', label: 'Two' },
        ],
      });

      expect(choices._tree).toBeNull();
      expect(choices.choiceList.element.getAttribute('role')).toBe('listbox');
      expect(choices.choiceList.element.querySelectorAll('[data-tree-node]')).toHaveLength(0);
      expect(choices.choiceList.element.querySelectorAll('[data-choice]')).toHaveLength(2);
    });
  });

  describe('selection through the store and form sync', () => {
    it('selects a leaf and syncs the store value, native option and tag', () => {
      mount();

      fireMouseDown(treeRow('fe'));

      expect(choices.getValue(true)).toEqual(['frontend-value']);
      expect(selectedOptionValues()).toEqual(['frontend-value']);
      expect(treeRow('fe').dataset.treeState).toBe('checked');
      expect(treeRow('fe').getAttribute('aria-checked')).toBe('true');
      expect(choices.itemList.element.textContent).toContain('Frontend');
      expect(optionSelected('frontend-value')).toBe(true);
    });

    it('checking a branch selects only its selectable leaves and shows mixed for partial selection', () => {
      mount();

      // Select a single leaf first -> Engineering is mixed
      fireMouseDown(treeRow('fe'));
      expect(treeRow('engineering').dataset.treeState).toBe('mixed');
      expect(treeRow('engineering').getAttribute('aria-checked')).toBe('mixed');
      expect(choices.getValue(true)).toEqual(['frontend-value']);

      // Checking Engineering batch-selects the remaining enabled leaf (Backend);
      // the disabled QA leaf is untouched.
      fireMouseDown(treeRow('engineering'));

      expect([...getValues()].sort()).toEqual(['backend-value', 'frontend-value']);
      expect(selectedOptionValues().sort()).toEqual(['backend-value', 'frontend-value']);
      expect(treeRow('engineering').dataset.treeState).toBe('checked');
      expect(treeRow('qa').dataset.treeState).toBe('unchecked');
      expect(optionSelected('qa-value')).toBe(false);

      // Unchecking the branch clears its selectable leaves only
      fireMouseDown(treeRow('engineering'));
      expect(choices.getValue(true)).toEqual([]);
      expect(selectedOptionValues()).toEqual([]);
      expect(treeRow('engineering').dataset.treeState).toBe('unchecked');
    });

    it('does not change disabled leaves when a parent branch is selected', () => {
      mount();

      fireMouseDown(treeRow('root'));

      const values = choices.getValue(true);
      // Root branch covers Acme Corp: enabled leaves fe/be/web/brand only
      expect([...values].sort()).toEqual(['backend-value', 'brand-value', 'frontend-value', 'web-value']);
      expect(values).not.toContain('qa-value');
      expect(values).not.toContain('legacy-one');
      expect(values).not.toContain('legacy-two');

      expect(optionSelected('qa-value')).toBe(false);
      expect(optionSelected('legacy-one')).toBe(false);
      expect(treeRow('legacy').dataset.treeState).toBe('unchecked');
    });

    it('cannot batch-select a fully disabled branch subtree', () => {
      mount();

      fireMouseDown(treeRow('legacy'));
      expect(choices.getValue(true)).toEqual([]);

      choices._treeToggleBranch('legacy');
      expect(choices.getValue(true)).toEqual([]);
      expect(selectedOptionValues()).toEqual([]);

      // Disabled leaf click is a no-op too
      fireMouseDown(treeRow('leg1'));
      expect(choices.getValue(true)).toEqual([]);
    });

    it('fires choice/change/addItem events for leaf and branch toggles', () => {
      mount();

      const choiceEvents: string[] = [];
      const changeValues: string[] = [];
      select.addEventListener(EventType.choice, (event) => {
        choiceEvents.push((event as CustomEvent).detail.value);
      });
      select.addEventListener(EventType.change, (event) => {
        changeValues.push((event as CustomEvent).detail.value);
      });

      fireMouseDown(treeRow('fe'));
      expect(choiceEvents).toContain('frontend-value');
      expect(changeValues).toContain('frontend-value');

      choiceEvents.length = 0;
      changeValues.length = 0;
      fireMouseDown(treeRow('engineering'));
      // fe already selected: branch adds only backend
      expect(choiceEvents).toEqual(['backend-value']);
      expect(changeValues).toEqual(['backend-value']);
    });

    it('removing a selected tag updates the tree tri-state and native select', () => {
      mount();
      fireMouseDown(treeRow('fe'));
      // Only fe selected => Engineering is mixed.
      expect(treeRow('engineering').dataset.treeState).toBe('mixed');

      const removeButton = choices.itemList.element.querySelector<HTMLButtonElement>('[data-button]');
      expect(removeButton).not.toBeNull();
      fireMouseDown(removeButton as HTMLButtonElement);

      expect(choices.getValue(true)).toEqual([]);
      expect(optionSelected('frontend-value')).toBe(false);
      expect(treeRow('fe').dataset.treeState).toBe('unchecked');
      expect(treeRow('engineering').dataset.treeState).toBe('unchecked');
    });

    it('honours initial selected leaves from tree data', () => {
      const data = TREE_DATA.map((node) => JSON.parse(JSON.stringify(node)) as TreeDataNode);
      const fe = data[0].children?.[0].children?.[0] as TreeDataNode;
      fe.selected = true;

      mount(data);
      expect(choices.getValue(true)).toEqual(['frontend-value']);
      expect(optionDefaultSelected('frontend-value')).toBe(true);
      expect(treeRow('fe').dataset.treeState).toBe('checked');
      expect(treeRow('engineering').dataset.treeState).toBe('mixed');
    });

    it('uses the configured valueComparer for programmatic selection', () => {
      mount(TREE_DATA, {
        valueComparer: (a: string, b: string) => a.toLowerCase() === b.toLowerCase(),
      });

      choices.setChoiceByValue('FRONTEND-VALUE');
      expect(choices.getValue(true)).toEqual(['frontend-value']);
      expect(treeRow('fe').dataset.treeState).toBe('checked');
    });
  });

  describe('expansion, collapse and keyboard', () => {
    it('expands/collapses branches with ArrowRight/ArrowLeft and moves between rows', () => {
      mount(); // all branches expanded by default

      // Highlight Engineering (depth 1 branch)
      choices._highlightTreeRow(treeRow('engineering'), false);
      expect(choices._treeHighlightKey).toBe('engineering');

      // Left collapses the expanded branch and keeps focus on it
      pressKey(KeyCodeMap.LEFT_KEY, 'ArrowLeft');
      expect(treeRow('engineering').getAttribute('aria-expanded')).toBe('false');
      expect(choices.choiceList.element.querySelector('[data-tree-key="fe"]')).toBeNull();
      expect(choices._treeHighlightKey).toBe('engineering');

      // Left again on a collapsed branch moves focus to its parent (Root)
      pressKey(KeyCodeMap.LEFT_KEY, 'ArrowLeft');
      expect(choices._treeHighlightKey).toBe('root');

      // Right on the expanded Root moves to its first visible child (Engineering)
      pressKey(KeyCodeMap.RIGHT_KEY, 'ArrowRight');
      expect(choices._treeHighlightKey).toBe('engineering');

      // Right on the collapsed Engineering expands it and reveals its leaves
      pressKey(KeyCodeMap.RIGHT_KEY, 'ArrowRight');
      expect(treeRow('engineering').getAttribute('aria-expanded')).toBe('true');
      expect(treeRow('fe')).not.toBeNull();

      // Right on an expanded branch moves to its first child (Frontend)
      pressKey(KeyCodeMap.RIGHT_KEY, 'ArrowRight');
      expect(choices._treeHighlightKey).toBe('fe');
    });

    it('starts collapsed when configured with defaultExpanded: false', () => {
      mount({ data: TREE_DATA, defaultExpanded: false });

      expect(choices.choiceList.element.querySelectorAll('[data-tree-node]')).toHaveLength(2);
      expect(treeRow('root').getAttribute('aria-expanded')).toBe('false');

      choices._highlightTreeRow(treeRow('root'), false);
      pressKey(KeyCodeMap.RIGHT_KEY, 'ArrowRight');
      expect(treeRow('root').getAttribute('aria-expanded')).toBe('true');
      expect(treeRow('engineering')).not.toBeNull();
    });

    it('traverses visible rows with ArrowDown/ArrowUp and toggles with Space', () => {
      mount();

      pressKey(KeyCodeMap.DOWN_KEY, 'ArrowDown');
      expect(choices._treeHighlightKey).toBe('root');

      pressKey(KeyCodeMap.DOWN_KEY, 'ArrowDown');
      expect(choices._treeHighlightKey).toBe('engineering');

      pressKey(KeyCodeMap.DOWN_KEY, 'ArrowDown');
      expect(choices._treeHighlightKey).toBe('fe');

      pressKey(KeyCodeMap.SPACE_KEY, ' ');
      expect(choices.getValue(true)).toEqual(['frontend-value']);
      expect(treeRow('fe').dataset.treeState).toBe('checked');
      // Highlight survives the re-render
      expect(choices._treeHighlightKey).toBe('fe');

      pressKey(KeyCodeMap.DOWN_KEY, 'ArrowDown');
      expect(choices._treeHighlightKey).toBe('be');
      pressKey(KeyCodeMap.SPACE_KEY, ' ');
      expect([...getValues()].sort()).toEqual(['backend-value', 'frontend-value']);
      expect(treeRow('engineering').dataset.treeState).toBe('checked');

      pressKey(KeyCodeMap.UP_KEY, 'ArrowUp');
      expect(choices._treeHighlightKey).toBe('fe');
    });

    it('toggles the highlighted branch with Space', () => {
      mount();
      choices._highlightTreeRow(treeRow('design'), false);

      pressKey(KeyCodeMap.SPACE_KEY, ' ');
      expect([...getValues()].sort()).toEqual(['brand-value', 'web-value']);
      expect(treeRow('design').dataset.treeState).toBe('checked');
    });

    it('clicking the expand toggle only collapses/expands, never selects', () => {
      mount();

      const engToggle = treeRow('engineering').querySelector<HTMLElement>('[data-tree-toggle]') as HTMLElement;
      fireMouseDown(engToggle);

      expect(treeRow('engineering').getAttribute('aria-expanded')).toBe('false');
      expect(choices.getValue(true)).toEqual([]);
      expect(choices.choiceList.element.querySelector('[data-tree-key="fe"]')).toBeNull();
    });
  });

  describe('search', () => {
    it('filters to matching leaves with full paths and does not select ancestors', () => {
      mount();

      choices.input.element.focus();
      choices._handleTreeSearch('frontend');

      const visibleKeys = Array.from(choices.choiceList.element.querySelectorAll<HTMLElement>('[data-tree-node]')).map(
        (row) => row.dataset.treeKey,
      );
      expect(visibleKeys).toEqual(['root', 'engineering', 'fe']);

      const feRow = treeRow('fe');
      expect(feRow.querySelector('.choices__tree-path')?.textContent).toBe('Acme Corp / Engineering');

      // Search alone never changes the selection
      expect(choices.getValue(true)).toEqual([]);
      expect(treeRow('engineering').dataset.treeState).toBe('unchecked');
    });

    it('drives filtering through the real input event path', () => {
      mount();
      choices.input.element.focus();
      choices.input.element.value = 'design';
      choices.input.element.dispatchEvent(new Event('input', { bubbles: true }));

      const visibleKeys = Array.from(choices.choiceList.element.querySelectorAll<HTMLElement>('[data-tree-node]')).map(
        (row) => row.dataset.treeKey,
      );
      // Design branch + its two leaves match (label/path)
      expect(visibleKeys).toEqual(['root', 'design', 'web', 'brand']);
    });

    it('checking a branch in filtered results only affects matching selectable leaves', () => {
      mount();
      choices.input.element.focus();
      choices._handleTreeSearch('engineering');

      // Filtered Engineering scope contains only the matching enabled leaf fe
      // (be does not match "engineering"? its path contains Engineering -> yes it matches!)
      // Use a leaf-specific query instead for a precise scope test.
      choices._handleTreeSearch('frontend');
      expect(
        Array.from(choices.choiceList.element.querySelectorAll('[data-tree-node]')).map(
          (r) => (r as HTMLElement).dataset.treeKey,
        ),
      ).toEqual(['root', 'engineering', 'fe']);

      fireMouseDown(treeRow('engineering'));
      expect(choices.getValue(true)).toEqual(['frontend-value']);
      // In the filtered view the branch appears fully checked (only candidate)
      expect(treeRow('engineering').dataset.treeState).toBe('checked');
      // The non-matching backend leaf was not touched
      expect(optionSelected('backend-value')).toBe(false);

      // Clearing the search recomputes mixed state over the full tree
      choices.input.element.value = '';
      choices.input.element.dispatchEvent(new Event('input', { bubbles: true }));

      expect(choices.choiceList.element.querySelectorAll('[data-tree-node]')).toHaveLength(15);
      expect(treeRow('engineering').dataset.treeState).toBe('mixed');

      // Now checking the branch completes the full subtree selection
      fireMouseDown(treeRow('engineering'));
      expect([...getValues()].sort()).toEqual(['backend-value', 'frontend-value']);
      expect(treeRow('engineering').dataset.treeState).toBe('checked');
    });

    it('keeps selected leaves and tags when searching and clearing', () => {
      mount();
      fireMouseDown(treeRow('web'));
      expect(choices.getValue(true)).toEqual(['web-value']);

      choices.input.element.focus();
      choices._handleTreeSearch('frontend');
      expect(choices.getValue(true)).toEqual(['web-value']);
      expect(choices.itemList.element.textContent).toContain('Web Design');

      choices._stopTreeSearch();
      expect(choices.getValue(true)).toEqual(['web-value']);
      expect(treeRow('web').dataset.treeState).toBe('checked');
    });

    it('shows a no-results notice for queries with no matches', () => {
      mount();
      choices.input.element.focus();
      choices._handleTreeSearch('zzzz-not-here');

      expect(choices.choiceList.element.textContent).toContain('No results found');
      expect(choices.choiceList.element.querySelectorAll('[data-tree-node]')).toHaveLength(0);
    });
  });

  describe('form reset and dynamic data', () => {
    it('restores the initial leaf selection on form reset', () => {
      container = document.createElement('div');
      const form = document.createElement('form');
      form.innerHTML = '<select multiple id="tree-select"></select>';
      container.appendChild(form);
      document.body.appendChild(container);
      select = form.querySelector<HTMLSelectElement>('#tree-select') as HTMLSelectElement;

      const data = JSON.parse(JSON.stringify(TREE_DATA)) as TreeDataNode[];
      (data[0].children?.[0].children?.[0] as TreeDataNode).selected = true;

      choices = new Choices(select, { silent: true, tree: data as never, removeItemButton: true });

      expect(choices.getValue(true)).toEqual(['frontend-value']);
      fireMouseDown(treeRow('be'));
      expect([...getValues()].sort()).toEqual(['backend-value', 'frontend-value']);

      form.dispatchEvent(new Event('reset', { bubbles: true, cancelable: true }));

      expect(choices.getValue(true)).toEqual(['frontend-value']);
      expect(optionSelected('backend-value')).toBe(false);
      expect(treeRow('engineering').dataset.treeState).toBe('mixed');
    });

    it('setTree replaces the tree and selection', () => {
      mount();
      fireMouseDown(treeRow('fe'));
      expect(choices.getValue(true)).toEqual(['frontend-value']);

      const newTree: TreeDataNode[] = [
        {
          nodeId: 'new-root',
          label: 'New Root',
          children: [{ nodeId: 'new-leaf', label: 'New Leaf', value: 'new-leaf-value', selected: true }],
        },
      ];
      choices.setTree(newTree);

      expect(choices._tree?.leaves.map((leaf) => leaf.key)).toEqual(['new-leaf']);
      expect(choices.choiceList.element.querySelectorAll('[data-tree-node]')).toHaveLength(2);
      expect(choices.getValue(true)).toEqual(['new-leaf-value']);
      expect(Array.from(select.options).map((option) => option.value)).toContain('new-leaf-value');
      // Old leaf options were removed with the replaced choices
      expect(select.querySelector('option[value="frontend-value"]')).toBeNull();
    });
  });
});
