import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import Choices from '../../../src/scripts/choices';
import { EventType, KeyCodeMap } from '../../../src';
import { TreeInputNode } from '../../../src/scripts/interfaces/tree';

const treeNodes: TreeInputNode[] = [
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
          { nodeId: 'portland', label: 'Portland', value: 'portland' },
          { nodeId: 'chicago', label: 'Chicago', value: 'chicago', selected: true },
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
          { nodeId: 'hamburg', label: 'Hamburg', value: 'hamburg' },
          { nodeId: 'mun', label: 'Munich', value: 'munich', disabled: true },
        ],
      },
      {
        nodeId: 'fr',
        label: 'France',
        children: [
          { nodeId: 'paris', label: 'Paris', value: 'paris' },
          { nodeId: 'lyon', label: 'Lyon', value: 'lyon' },
        ],
      },
    ],
  },
  {
    nodeId: 'archive',
    label: 'Archive (disabled subtree)',
    disabled: true,
    children: [
      {
        nodeId: 'archive-legacy',
        label: 'Legacy region',
        children: [
          { nodeId: 'old-a', label: 'Old Town A', value: 'old-a' },
          { nodeId: 'old-b', label: 'Old Town B', value: 'old-b', disabled: true },
        ],
      },
    ],
  },
  {
    nodeId: 'dupes',
    label: 'Duplicate labels',
    children: [
      {
        nodeId: 'central-1',
        label: 'Central',
        children: [{ nodeId: 'hub-1', label: 'Central Hub', value: 'hub-1' }],
      },
      {
        nodeId: 'central-2',
        label: 'Central',
        children: [{ nodeId: 'hub-2', label: 'Central Hub', value: 'hub-2' }],
      },
    ],
  },
];

describe('Choices tree multi-select', () => {
  let form: HTMLFormElement;
  let select: HTMLSelectElement;
  let instance: Choices;

  const setup = (config: Record<string, unknown> = {}, withForm = true): Choices => {
    document.body.innerHTML = withForm
      ? '<form id="tree-form"><select id="tree-select" name="tree" multiple></select></form>'
      : '<select id="tree-select" name="tree" multiple></select>';
    form = document.getElementById('tree-form') as HTMLFormElement;
    select = document.getElementById('tree-select') as HTMLSelectElement;
    instance = new Choices(select, {
      silent: true,
      tree: { nodes: treeNodes, expandAll: true },
      ...config,
    });

    return instance;
  };

  const row = (nodeId: string): HTMLElement =>
    instance.choiceList.element.querySelector<HTMLElement>(`[data-tree-node="${nodeId}"]`)!;

  const rowIds = (): string[] =>
    Array.from(instance.choiceList.element.querySelectorAll<HTMLElement>('[data-tree-node]')).map(
      (el) => el.dataset.treeNode as string,
    );

  const pressKey = (keyCode: number, key: string): ReturnType<typeof vi.fn> => {
    const preventDefault = vi.fn();
    instance._onKeyDown({ keyCode, key, preventDefault } as unknown as KeyboardEvent);

    return preventDefault;
  };

  const mousedownOn = (el: Element): void => {
    el.dispatchEvent(new MouseEvent('mousedown', { bubbles: true, cancelable: true }));
  };

  const typeSearch = (value: string): void => {
    instance.input.element.value = value;
    instance.input.element.dispatchEvent(new Event('input', { bubbles: true }));
  };

  const nativeSelectedValues = (): string[] =>
    Array.from(select.querySelectorAll('option'))
      .filter((option) => option.selected)
      .map((option) => option.value);

  const leafValues = (): string[] => instance.getValue(true) as string[];

  const optionSelected = (value: string): boolean =>
    (select.querySelector(`option[value="${value}"]`) as HTMLOptionElement | null)?.selected === true;

  afterEach(() => {
    instance?.destroy();
    document.body.innerHTML = '';
  });

  describe('rendering and ARIA', () => {
    beforeEach(() => {
      setup();
    });

    it('activates tree mode only for the multiple select and exposes the controller', () => {
      expect(instance._tree).not.toBeNull();
      expect(instance._isSelectMultipleElement).toBe(true);
      expect(instance.config.tree).not.toBeNull();
      expect(instance.choiceList.element.getAttribute('role')).toBe('tree');
      expect(instance.choiceList.element.getAttribute('aria-multiselectable')).toBe('true');
      expect(instance.containerOuter.element.getAttribute('aria-haspopup')).toBe('tree');
    });

    it('renders every node with the correct treeitem ARIA hierarchy', () => {
      // 4 roots + 7 nested branches + 14 leaves = 25 nodes (all expanded).
      expect(rowIds()).toHaveLength(25);

      const root = row('na');
      expect(root.getAttribute('role')).toBe('treeitem');
      expect(root.getAttribute('aria-level')).toBe('1');
      expect(root.getAttribute('aria-expanded')).toBe('true');

      const country = row('us');
      expect(country.getAttribute('aria-level')).toBe('2');
      expect(country.getAttribute('aria-expanded')).toBe('true');

      const leaf = row('chicago');
      expect(leaf.getAttribute('aria-level')).toBe('3');
      expect(leaf.hasAttribute('aria-expanded')).toBe(false);
      expect(leaf.getAttribute('aria-checked')).toBe('true');
    });

    it('renders duplicate labels as distinct nodes with distinct ids/values', () => {
      const springfields = instance.choiceList.element.querySelectorAll<HTMLElement>(
        '[data-tree-node] .choices__tree-label',
      );
      const springfieldLabels = Array.from(springfields)
        .filter((el) => el.textContent === 'Springfield')
        .map((el) => el.closest<HTMLElement>('[data-tree-node]')?.dataset.treeNode);
      expect(springfieldLabels).toEqual(['spf-il', 'spf-or']);

      const centralRows = ['central-1', 'central-2'].map((id) => row(id));
      centralRows.forEach((el) => expect(el.querySelector('.choices__tree-label')?.textContent).toBe('Central'));
      expect(row('hub-1').querySelector('.choices__tree-label')?.textContent).toBe('Central Hub');
      expect(row('hub-2').querySelector('.choices__tree-label')?.textContent).toBe('Central Hub');
    });

    it('marks disabled leaves and disabled subtrees as aria-disabled with disabled options', () => {
      expect(row('mun').getAttribute('aria-disabled')).toBe('true');
      expect(row('archive').getAttribute('aria-disabled')).toBe('true');
      expect(row('archive-legacy').getAttribute('aria-disabled')).toBe('true');
      expect(row('old-a').getAttribute('aria-disabled')).toBe('true');
      expect(row('old-b').getAttribute('aria-disabled')).toBe('true');
      expect(row('ber').hasAttribute('aria-disabled')).toBe(false);

      const options = Array.from(select.querySelectorAll('option'));
      const byValue = (value: string): HTMLOptionElement =>
        options.find((option) => option.value === value) as HTMLOptionElement;
      expect(byValue('munich').disabled).toBe(true);
      expect(byValue('old-a').disabled).toBe(true);
      expect(byValue('old-b').disabled).toBe(true);
      expect(byValue('berlin').disabled).toBe(false);
    });

    it('syncs initial selected leaves to the store value and native select', () => {
      expect(instance.getValue(true)).toEqual(['chicago', 'berlin']);
      expect(nativeSelectedValues()).toEqual(['chicago', 'berlin']);
      expect(select.querySelector('option[value="chicago"]')?.hasAttribute('selected')).toBe(true);
      expect(select.querySelector('option[value="berlin"]')?.hasAttribute('selected')).toBe(true);

      // Initial tri-state derived over selectable leaves only.
      expect(row('chicago').getAttribute('aria-checked')).toBe('true');
      expect(row('ber').getAttribute('aria-checked')).toBe('true');
      // Germany: Berlin selected, Hamburg off, Munich disabled/excluded -> mixed.
      expect(row('de').getAttribute('aria-checked')).toBe('mixed');
      expect(row('us').getAttribute('aria-checked')).toBe('mixed'); // Chicago selected among 4
      expect(row('na').getAttribute('aria-checked')).toBe('mixed');
      expect(row('archive').getAttribute('aria-checked')).toBe('false');
    });
  });

  describe('pointer selection', () => {
    beforeEach(() => {
      setup();
    });

    it('checking a mixed branch selects every selectable leaf and syncs form values', () => {
      const addEvents: string[] = [];
      const changeValues: string[] = [];
      select.addEventListener(EventType.addItem, (event) => addEvents.push((event as CustomEvent).detail.value));
      select.addEventListener(EventType.change, (event) => changeValues.push((event as CustomEvent).detail.value));

      mousedownOn(row('us'));

      // Chicago was already selected; the two Springfields and Portland are now selected.
      expect(leafValues().sort()).toEqual(['chicago', 'berlin', 'springfield-il', 'springfield-or', 'portland'].sort());
      expect(nativeSelectedValues().sort()).toEqual(
        ['chicago', 'berlin', 'springfield-il', 'springfield-or', 'portland'].sort(),
      );
      expect(row('us').getAttribute('aria-checked')).toBe('true');
      expect(row('na').getAttribute('aria-checked')).toBe('mixed'); // Toronto still off
      expect(addEvents).toContain('springfield-il');
      expect(addEvents).toContain('springfield-or');
      expect(addEvents).toContain('portland');
      expect(changeValues).toContain('springfield-il');

      // Disabled Munich is untouched by the Germany/US actions.
      expect(nativeSelectedValues()).not.toContain('munich');
      expect(row('mun').getAttribute('aria-checked')).toBe('false');
    });

    it('clicking a branch cycles mixed -> checked -> unchecked over selectable leaves', () => {
      // Germany starts mixed: Berlin selected, Hamburg not, Munich disabled.
      expect(row('de').getAttribute('aria-checked')).toBe('mixed');

      mousedownOn(row('de')); // mixed click selects every selectable target (adds Hamburg)
      expect(row('de').getAttribute('aria-checked')).toBe('true');
      expect(instance.getValue(true)).toContain('hamburg');
      expect(nativeSelectedValues()).toContain('hamburg');
      expect(nativeSelectedValues()).not.toContain('munich');

      mousedownOn(row('de')); // checked click unchecks all selectable leaves
      expect(instance.getValue(true)).not.toContain('berlin');
      expect(instance.getValue(true)).not.toContain('hamburg');
      expect(nativeSelectedValues()).not.toContain('berlin');
      expect(nativeSelectedValues()).not.toContain('hamburg');
      expect(row('de').getAttribute('aria-checked')).toBe('false');
      expect(row('ber').getAttribute('aria-checked')).toBe('false');
      expect(row('hamburg').getAttribute('aria-checked')).toBe('false');

      mousedownOn(row('de')); // selecting again restores Berlin + Hamburg
      expect(instance.getValue(true)).toContain('berlin');
      expect(instance.getValue(true)).toContain('hamburg');
      expect(row('de').getAttribute('aria-checked')).toBe('true');
    });

    it('does not select anything when a disabled branch or disabled leaf is clicked', () => {
      const before = instance.getValue(true);
      mousedownOn(row('archive'));
      mousedownOn(row('archive-legacy'));
      mousedownOn(row('old-a'));
      mousedownOn(row('mun'));

      expect(instance.getValue(true)).toEqual(before);
      expect(nativeSelectedValues()).toEqual(['chicago', 'berlin']);
      expect(row('archive').getAttribute('aria-checked')).toBe('false');
      expect(row('mun').getAttribute('aria-checked')).toBe('false');
    });

    it('toggles a single leaf on click', () => {
      mousedownOn(row('tor'));
      expect(instance.getValue(true)).toContain('toronto');
      expect(row('tor').getAttribute('aria-checked')).toBe('true');
      expect(optionSelected('toronto')).toBe(true);

      mousedownOn(row('tor'));
      expect(instance.getValue(true)).not.toContain('toronto');
      expect(row('tor').getAttribute('aria-checked')).toBe('false');
      expect(optionSelected('toronto')).toBe(false);
    });

    it('toggles expansion only when the caret is clicked', () => {
      const usCaret = row('us').querySelector<HTMLElement>('[data-tree-expand]')!;
      expect(row('us').getAttribute('aria-expanded')).toBe('true');

      mousedownOn(usCaret);
      expect(row('us').getAttribute('aria-expanded')).toBe('false');
      expect(instance.choiceList.element.querySelector('[data-tree-node="spf-il"]')).toBeNull();
      // Selection is unaffected by collapsing.
      expect(instance.getValue(true)).toEqual(['chicago', 'berlin']);

      mousedownOn(usCaret);
      expect(row('us').getAttribute('aria-expanded')).toBe('true');
      expect(instance.choiceList.element.querySelector('[data-tree-node="spf-il"]')).not.toBeNull();
    });
  });

  describe('keyboard interaction', () => {
    beforeEach(() => {
      setup();
      instance.dropdown.isActive = true;
      instance.input.element.focus();
    });

    it('traverses visible nodes with arrow keys and tracks the cursor', () => {
      expect(row('na').classList.contains('is-highlighted')).toBe(true);

      pressKey(KeyCodeMap.DOWN_KEY, 'ArrowDown');
      expect(row('us').classList.contains('is-highlighted')).toBe(true);

      // Right on an expanded branch moves to its first visible child.
      pressKey(KeyCodeMap.RIGHT_KEY, 'ArrowRight');
      expect(row('spf-il').classList.contains('is-highlighted')).toBe(true);

      pressKey(KeyCodeMap.DOWN_KEY, 'ArrowDown');
      expect(row('spf-or').classList.contains('is-highlighted')).toBe(true);

      pressKey(KeyCodeMap.UP_KEY, 'ArrowUp');
      expect(row('spf-il').classList.contains('is-highlighted')).toBe(true);
    });

    it('collapses with Left and moves to the parent when collapsed', () => {
      instance._tree?.highlightRow(row('us'));

      pressKey(KeyCodeMap.LEFT_KEY, 'ArrowLeft');
      expect(row('us').getAttribute('aria-expanded')).toBe('false');
      expect(instance.choiceList.element.querySelector('[data-tree-node="chi"]')).toBeNull();
      expect(row('us').classList.contains('is-highlighted')).toBe(true);

      pressKey(KeyCodeMap.LEFT_KEY, 'ArrowLeft');
      // Already collapsed -> move highlight to the parent root.
      expect(row('na').classList.contains('is-highlighted')).toBe(true);

      pressKey(KeyCodeMap.RIGHT_KEY, 'ArrowRight');
      expect(row('na').getAttribute('aria-expanded')).toBe('true');
      expect(row('us').classList.contains('is-highlighted')).toBe(true);
    });

    it('toggles the highlighted node with Space and prevents the default', () => {
      instance._tree?.highlightRow(row('paris'));
      const preventDefault = pressKey(KeyCodeMap.SPACE_KEY, ' ');

      expect(preventDefault).toHaveBeenCalled();
      expect(instance.getValue(true)).toContain('paris');
      expect(row('paris').getAttribute('aria-checked')).toBe('true');

      pressKey(KeyCodeMap.SPACE_KEY, ' ');
      expect(instance.getValue(true)).not.toContain('paris');
    });

    it('does not toggle a disabled node with Space', () => {
      instance._tree?.highlightRow(row('mun'));
      pressKey(KeyCodeMap.SPACE_KEY, ' ');
      expect(instance.getValue(true)).toEqual(['chicago', 'berlin']);
      expect(row('mun').getAttribute('aria-checked')).toBe('false');
    });

    it('moves to first/last visible node with Home/End', () => {
      pressKey(KeyCodeMap.END_KEY, 'End');
      expect(row('hub-2').classList.contains('is-highlighted')).toBe(true);

      pressKey(KeyCodeMap.HOME_KEY, 'Home');
      expect(row('na').classList.contains('is-highlighted')).toBe(true);
    });

    it('Escape uses the standard close path and clears the tree search', () => {
      typeSearch('springfield');
      expect(instance._tree?.treeModel.isSearching).toBe(true);

      const hideSpy = vi.spyOn(instance, 'hideDropdown').mockReturnValue(instance);
      const stopPropagation = vi.fn();
      const preventDefault = vi.fn();
      instance._onKeyDown({
        keyCode: KeyCodeMap.ESC_KEY,
        key: 'Escape',
        preventDefault,
        stopPropagation,
      } as unknown as KeyboardEvent);

      expect(preventDefault).toHaveBeenCalled();
      expect(stopPropagation).toHaveBeenCalled();
      expect(hideSpy).toHaveBeenCalledWith(true);
      expect(instance._tree?.treeModel.isSearching).toBe(false);
      expect(instance.input.element.value).toBe('');
    });
  });

  describe('search and filtering', () => {
    beforeEach(() => {
      setup();
    });

    it('shows matching leaves with full ancestor paths and emits search events', () => {
      const searchHandler = vi.fn();
      select.addEventListener(EventType.search, searchHandler);

      typeSearch('Springfield');

      expect(rowIds()).toEqual(['na', 'us', 'spf-il', 'spf-or']);
      const path = row('spf-il').querySelector<HTMLElement>('.choices__tree-path');
      expect(path?.textContent).toBe('North America / United States');
      expect(instance.choiceList.element.classList.contains('is-searching')).toBe(true);

      expect(searchHandler).toHaveBeenCalledTimes(1);
      expect(searchHandler.mock.calls[0][0].detail).toMatchObject({
        value: 'Springfield',
        resultCount: 2,
      });
    });

    it('scopes a filtered branch action to matching leaves and recomputes mixed state after clearing', () => {
      // Initial state: Chicago and Berlin selected (US branch mixed).
      typeSearch('springfield');
      expect(rowIds()).toEqual(['na', 'us', 'spf-il', 'spf-or']);

      // Checking US in the filter only toggles the two matching Springfields.
      mousedownOn(row('us'));
      expect(leafValues().sort()).toEqual(['chicago', 'berlin', 'springfield-il', 'springfield-or'].sort());
      // Filtered tri-state is computed over the two visible targets -> checked.
      expect(row('us').getAttribute('aria-checked')).toBe('true');

      // Clear search: the full tree returns and mixed state is recomputed over all leaves.
      // US now has Chicago + both Springfields selected but Portland still off -> mixed.
      typeSearch('');
      expect(rowIds()).toHaveLength(25);
      expect(row('us').getAttribute('aria-checked')).toBe('mixed');
      expect(row('na').getAttribute('aria-checked')).toBe('mixed'); // Toronto/Portland still off

      // Clicking the mixed US branch selects every remaining selectable leaf (Portland).
      mousedownOn(row('us'));
      expect(row('us').getAttribute('aria-checked')).toBe('true');
      expect(instance.getValue(true)).toContain('portland');

      // Clicking the checked branch removes all of its leaves.
      mousedownOn(row('us'));
      expect(instance.getValue(true)).toEqual(['berlin']);

      // Select just Chicago -> US is mixed in the full tree.
      mousedownOn(row('chicago'));
      expect(row('us').getAttribute('aria-checked')).toBe('mixed');

      // In a filtered view the two Springfields are the only targets and are unchecked.
      typeSearch('springfield');
      expect(row('us').getAttribute('aria-checked')).toBe('false');
      mousedownOn(row('us'));
      expect(row('us').getAttribute('aria-checked')).toBe('true');

      // Clearing again recomputes the full branch: Chicago + Springfields on, Portland off -> mixed.
      typeSearch('');
      expect(row('us').getAttribute('aria-checked')).toBe('mixed');
      expect(leafValues().sort()).toEqual(['berlin', 'chicago', 'springfield-il', 'springfield-or'].sort());
    });

    it('preserves the selection set through collapsing and searching', () => {
      mousedownOn(row('tor'));
      mousedownOn(row('paris'));
      const valuesBefore = leafValues().slice().sort();

      mousedownOn(row('us').querySelector('[data-tree-expand]')!);
      typeSearch('germany');
      typeSearch('');
      mousedownOn(row('us').querySelector('[data-tree-expand]')!);

      expect(leafValues().slice().sort()).toEqual(valuesBefore);
    });

    it('shows a no-results notice for queries with no matches', () => {
      typeSearch('no-such-node');
      expect(instance.choiceList.element.querySelector('.choices__notice')).not.toBeNull();
      expect(instance.choiceList.element.querySelector('.choices__notice')?.textContent).toBe('No results found');
    });
  });

  describe('form integration', () => {
    it('restores the initial leaf selection on form reset', () => {
      setup({}, true);
      mousedownOn(row('tor'));
      mousedownOn(row('paris'));
      expect(instance.getValue(true)).toHaveLength(4);

      form.dispatchEvent(new Event('reset', { bubbles: true }));

      expect(instance.getValue(true)).toEqual(['chicago', 'berlin']);
      expect(nativeSelectedValues()).toEqual(['chicago', 'berlin']);
      expect(row('tor').getAttribute('aria-checked')).toBe('false');
      expect(row('paris').getAttribute('aria-checked')).toBe('false');
      expect(row('us').getAttribute('aria-checked')).toBe('mixed');
    });

    it('works with setChoiceByValue and the configured valueComparer', () => {
      setup(
        {
          tree: {
            nodes: [
              {
                nodeId: 'root',
                label: 'Root',
                children: [
                  { nodeId: 'num-1', label: 'One', value: 1 },
                  { nodeId: 'num-2', label: 'Two', value: 2 },
                ],
              },
            ],
          },
          valueComparer: (value1: unknown, value2: unknown): boolean => String(value1) === String(value2),
        },
        false,
      );

      instance.setChoiceByValue('2');
      expect(instance.getValue(true)).toEqual([2]);
      expect(row('num-2').getAttribute('aria-checked')).toBe('true');
      expect(row('root').getAttribute('aria-checked')).toBe('mixed');
      // The native option value is the stringified number.
      expect(optionSelected('2')).toBe(true);
    });

    it('keeps the default flat interface available when tree is not configured', () => {
      document.body.innerHTML = '<select id="flat-select" multiple></select>';
      select = document.getElementById('flat-select') as HTMLSelectElement;
      instance = new Choices(select, {
        silent: true,
        choices: [
          { value: 'a', label: 'Alpha' },
          { value: 'b', label: 'Beta' },
        ],
      });

      expect(instance._tree).toBeNull();
      expect(instance.choiceList.element.getAttribute('role')).toBe('listbox');
      const flatChoices = instance.choiceList.element.querySelectorAll('[data-choice]');
      expect(flatChoices).toHaveLength(2);
      expect(flatChoices[0].getAttribute('role')).toBe('option');

      instance.setChoiceByValue('b');
      expect(instance.getValue(true)).toEqual(['b']);
    });
  });
});
