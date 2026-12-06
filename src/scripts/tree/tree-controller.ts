// eslint-disable-next-line import/no-cycle
import type Choices from '../choices';
import { KeyCodeMap } from '../interfaces/keycode-map';
import { EventType } from '../interfaces/event-type';
import { NoticeTypes } from '../interfaces/templates';
import WrappedSelect from '../components/wrapped-select';
import {
  addClassesToElement,
  getClassNames,
  getClassNamesSelector,
  isScrolledIntoView,
  removeClassesFromElement,
  resolveStringFunction,
  setElementHtml,
} from '../lib/utils';
import { TreeModel, TreeNode } from './tree-model';
import { ChoiceFull } from '../interfaces/choice-full';
import { TreeCheckState } from '../interfaces/tree';

const CHECK_STATE_ARIA: Record<TreeCheckState, string> = {
  checked: 'true',
  mixed: 'mixed',
  unchecked: 'false',
};

/**
 * Renders the {@link TreeModel} inside the existing Choices dropdown list and
 * translates tree gestures (pointer, keyboard, search) into the existing store
 * item actions. The tree never stores its own selection: every toggle calls
 * `Choices._addItem` / `Choices._removeItem` on the linked leaf ChoiceFull, so
 * the store, emitted events and the backing `<select>` stay in sync through the
 * standard pipeline.
 */
export class TreeController {
  private readonly choices: Choices;

  private readonly model: TreeModel;

  private readonly listEl: HTMLElement;

  private highlightedNodeId: string | null = null;

  constructor(choices: Choices, model: TreeModel) {
    this.choices = choices;
    this.model = model;
    this.listEl = choices.choiceList.element;

    const { classNames } = choices.config;
    addClassesToElement(this.listEl, classNames.tree);
    this.listEl.setAttribute('role', 'tree');
    this.listEl.setAttribute('aria-multiselectable', 'true');
    this.choices.containerOuter.element.setAttribute('aria-haspopup', 'tree');

    this.render();
  }

  get treeModel(): TreeModel {
    return this.model;
  }

  /** Full reconciliation of rows for the current expansion/search state. */
  render(): void {
    this.syncBackingOptions();

    const { config } = this.choices;
    const rows = this.model.getVisibleRows();
    const fragment = document.createDocumentFragment();

    rows.forEach((node) => {
      fragment.appendChild(this.ensureRow(node));
    });

    if (rows.length === 0) {
      fragment.appendChild(this.createNotice());
    }

    const searchingClass = getClassNames(config.classNames.treeSearchingState);
    this.listEl.classList.toggle(searchingClass[0], this.model.isSearching);

    // Replacing children can reset scroll position; preserve it across re-renders.
    const { scrollTop } = this.listEl;
    this.listEl.replaceChildren(fragment);
    this.listEl.scrollTop = scrollTop;

    const current = this.highlightedNodeId ? this.model.getNodeById(this.highlightedNodeId) : null;
    if (current && rows.indexOf(current) !== -1) {
      this.applyHighlight(current, false);
    } else if (rows.length > 0) {
      this.setHighlight(rows[0], false);
    } else {
      this.clearHighlight();
    }
  }

  /** Re-applies the keyboard cursor after the dropdown is (re)opened. */
  onDropdownShown(): void {
    const node = this.highlightedNodeId ? this.model.getNodeById(this.highlightedNodeId) : null;
    if (node && node.rowEl) {
      this.applyHighlight(node, false);
    }

    // Mirror the flat dropdown's scroll-to-selected behaviour using checked rows.
    const firstChecked = this.listEl.querySelector<HTMLElement>('[data-tree-node][aria-checked="true"]');
    if (firstChecked && !isScrolledIntoView(firstChecked, this.listEl)) {
      this.listEl.scrollTop = firstChecked.offsetTop;
    }
  }

  expandAll(): void {
    this.model.expandAllBranches();
    this.render();
  }

  collapseAll(): void {
    this.model.collapseAllBranches();
    this.render();
  }

  /** Handles the shared search input; tree filtering is presentation-only. */
  handleSearchInput(value: string): void {
    const { config } = this.choices;
    const rawValue = value || '';
    const effective = rawValue.trim().length >= config.searchFloor ? rawValue : '';
    const result = this.model.setQuery(effective);

    this.render();

    if (result.rows.length > 0) {
      this.setHighlight(result.rows[0], false);
    } else {
      this.clearHighlight();
    }

    this.choices.passedElement.triggerEvent(EventType.search, {
      value: rawValue,
      resultCount: result.matchCount,
    });
  }

  /** Restores the initial leaf selection after a native form reset. */
  handleFormReset(): void {
    this.model.clearQuery();

    this.choices._store.withTxn(() => {
      this.choices._store.items.slice().forEach((item) => {
        this.choices._removeItem(item);
      });

      this.model.leaves.forEach((node) => {
        if (node.initialSelected && node.choice && !node.choice.selected) {
          this.choices._addItem(node.choice, true, false);
        }
      });
    });

    this.render();
  }

  /** Pointer activation routed from Choices' capture mousedown listener. */
  handlePointerDown(rowEl: HTMLElement, event: MouseEvent): void {
    const node = this.model.getNodeById(rowEl.dataset.treeNode ?? null);
    if (!node) {
      return;
    }

    this.setHighlight(node, false);

    const target = event.target as Element | null;
    const isExpandToggle = !!target && target.closest('[data-tree-expand]') !== null;

    if (isExpandToggle && node.isBranch) {
      this.model.toggleExpanded(node);
      this.render();
      this.setHighlight(node, false);

      return;
    }

    this.activateNode(node);
  }

  /** Mouse hover routing from Choices' mouseover listener. */
  highlightRow(rowEl: HTMLElement): void {
    const node = this.model.getNodeById(rowEl.dataset.treeNode ?? null);
    if (node) {
      this.setHighlight(node, false);
    }
  }

  /** Keyboard routing from Choices' keydown listener. */
  handleKeyDown(event: KeyboardEvent): void {
    const rows = this.model.getVisibleRows();
    if (rows.length === 0) {
      return;
    }

    const current = this.highlightedNodeId ? this.model.getNodeById(this.highlightedNodeId) : null;

    switch (event.keyCode) {
      case KeyCodeMap.DOWN_KEY:
      case KeyCodeMap.PAGE_DOWN_KEY:
        event.preventDefault();
        this.moveHighlight(1, rows, current);
        break;
      case KeyCodeMap.UP_KEY:
      case KeyCodeMap.PAGE_UP_KEY:
        event.preventDefault();
        this.moveHighlight(-1, rows, current);
        break;
      case KeyCodeMap.RIGHT_KEY:
        event.preventDefault();
        this.handleRight(current ?? rows[0], rows);
        break;
      case KeyCodeMap.LEFT_KEY:
        event.preventDefault();
        this.handleLeft(current ?? rows[0]);
        break;
      case KeyCodeMap.HOME_KEY:
        event.preventDefault();
        this.setHighlight(rows[0], true);
        break;
      case KeyCodeMap.END_KEY:
        event.preventDefault();
        this.setHighlight(rows[rows.length - 1], true);
        break;
      case KeyCodeMap.ESC_KEY:
        event.preventDefault();
        // Reuse the standard close path (removes cursor styles, hides the dropdown).
        this.choices._onEscapeKey(event, true);
        // Tree search is presentation state; reset it together with the query input.
        this.model.clearQuery();
        this.choices.input.clear();
        this.render();
        break;
      case KeyCodeMap.SPACE_KEY:
      case KeyCodeMap.ENTER_KEY:
        event.preventDefault();
        this.setHighlight(current ?? rows[0], false);
        this.activateNode(current ?? rows[0]);
        break;
      default:
        // Printable characters fall through to the search input, which emits `input`.
        break;
    }
  }

  private activateNode(node: TreeNode): void {
    if (this.choices.containerOuter.isDisabled || this.choices.passedElement.isDisabled) {
      return;
    }

    // Disabled nodes (including descendants of a disabled branch) cannot toggle.
    if (node.effectiveDisabled) {
      return;
    }

    if (node.isLeaf) {
      this.toggleLeaf(node);

      return;
    }

    this.toggleBranch(node);
  }

  private toggleLeaf(node: TreeNode): void {
    const { choice } = node;
    if (!choice) {
      return;
    }

    if (choice.selected) {
      this.choices._removeItem(choice);
      this.choices._triggerChange(choice.value);
    } else {
      this.choices._store.withTxn(() => {
        this.choices._addItem(choice, true, true);
      });
      this.choices._triggerChange(choice.value);
    }

    this.render();
    this.setHighlight(node, false);
  }

  private toggleBranch(node: TreeNode): void {
    const targets = this.model.getToggleTargets(node);
    if (targets.length === 0) {
      return;
    }

    const shouldSelect = !targets.every((leaf) => leaf.choice?.selected === true);
    const changed: ChoiceFull[] = [];

    this.choices._store.withTxn(() => {
      if (shouldSelect) {
        const room = this.availableSlots();
        targets
          .filter((leaf) => leaf.choice && !leaf.choice.selected)
          .slice(0, room)
          .forEach((leaf) => {
            if (leaf.choice) {
              this.choices._addItem(leaf.choice, true, true);
              changed.push(leaf.choice);
            }
          });
      } else {
        targets.forEach((leaf) => {
          if (leaf.choice && leaf.choice.selected) {
            this.choices._removeItem(leaf.choice);
            changed.push(leaf.choice);
          }
        });
      }
    });

    changed.forEach((choice) => this.choices._triggerChange(choice.value));

    this.render();
    this.setHighlight(node, false);
  }

  private availableSlots(): number {
    const { maxItemCount } = this.choices.config;
    if (maxItemCount > 0) {
      return Math.max(0, maxItemCount - this.choices._store.items.length);
    }

    return Number.POSITIVE_INFINITY;
  }

  private moveHighlight(direction: 1 | -1, rows: TreeNode[], current: TreeNode | null): void {
    let index = current ? rows.indexOf(current) : -1;

    if (index === -1) {
      this.setHighlight(direction > 0 ? rows[0] : rows[rows.length - 1], true);

      return;
    }

    index = Math.min(rows.length - 1, Math.max(0, index + direction));
    this.setHighlight(rows[index], true);
  }

  private handleRight(node: TreeNode, rows: TreeNode[]): void {
    if (node.isBranch && !this.model.isExpanded(node)) {
      this.model.expand(node);
      this.render();
      this.setHighlight(node, false);

      return;
    }

    if (node.isBranch) {
      const index = rows.indexOf(node);
      const next = rows[index + 1];
      if (next && next.depth > node.depth) {
        this.setHighlight(next, true);
      }
    }
  }

  private handleLeft(node: TreeNode): void {
    if (node.isBranch && this.model.isExpanded(node)) {
      this.model.collapse(node);
      this.render();
      this.setHighlight(node, false);

      return;
    }

    if (node.parent) {
      this.setHighlight(node.parent, true);
    }
  }

  private setHighlight(node: TreeNode, scroll: boolean): void {
    this.applyHighlight(node, scroll);
  }

  private applyHighlight(node: TreeNode, scroll: boolean): void {
    this.highlightedNodeId = node.nodeId;

    const selector = getClassNamesSelector(this.choices.config.classNames.highlightedState);
    this.listEl.querySelectorAll<HTMLElement>(selector).forEach((el) => {
      removeClassesFromElement(el, this.choices.config.classNames.highlightedState);
    });

    const { rowEl } = node;
    if (!rowEl) {
      return;
    }

    addClassesToElement(rowEl, this.choices.config.classNames.highlightedState);

    if (this.choices.dropdown.isActive) {
      this.choices.input.setActiveDescendant(rowEl.id);
      this.choices.containerOuter.setActiveDescendant(rowEl.id);
    }

    this.choices.passedElement.triggerEvent(EventType.highlightChoice, { el: rowEl });

    if (scroll && !isScrolledIntoView(rowEl, this.listEl, 1)) {
      this.choices.choiceList.scrollToChildElement(rowEl, 1);
    } else if (scroll && !isScrolledIntoView(rowEl, this.listEl, -1)) {
      this.choices.choiceList.scrollToChildElement(rowEl, -1);
    }
  }

  private clearHighlight(): void {
    this.highlightedNodeId = null;
    const selector = getClassNamesSelector(this.choices.config.classNames.highlightedState);
    this.listEl.querySelectorAll<HTMLElement>(selector).forEach((el) => {
      removeClassesFromElement(el, this.choices.config.classNames.highlightedState);
    });
  }

  private syncBackingOptions(): void {
    const backingOptions = this.choices._store.choices.filter((choice) => !choice.element);
    if (backingOptions.length) {
      (this.choices.passedElement as WrappedSelect).addOptions(backingOptions);
    }
  }

  private createNotice(): HTMLElement {
    const { config } = this.choices;
    const text = this.model.isSearching
      ? resolveStringFunction(config.noResultsText)
      : resolveStringFunction(config.noChoicesText);
    const type = this.model.isSearching ? NoticeTypes.noResults : NoticeTypes.noChoices;

    return this.choices._templates.notice(config, text, type);
  }

  private ensureRow(node: TreeNode): HTMLElement {
    if (node.rowEl) {
      this.updateRow(node);

      return node.rowEl;
    }

    const { config } = this.choices;
    const { classNames } = config;
    const row = document.createElement('div');
    row.id = `${this.choices._baseId}-tree-node-${node.uid}`;

    addClassesToElement(row, config.classNames.item);
    addClassesToElement(row, classNames.itemChoice);
    addClassesToElement(row, classNames.treeNode);
    addClassesToElement(row, node.isBranch ? classNames.treeNodeBranch : classNames.treeNodeLeaf);

    row.dataset.treeNode = node.nodeId;
    row.dataset.treeDepth = String(node.depth + 1);
    row.setAttribute('role', 'treeitem');
    row.setAttribute('aria-level', String(node.depth + 1));
    row.style.setProperty('--choices-tree-depth', String(node.depth));

    const caret = document.createElement('span');
    addClassesToElement(caret, classNames.treeCaret);
    caret.setAttribute('aria-hidden', 'true');
    if (node.isBranch) {
      caret.dataset.treeExpand = '';
    } else {
      caret.classList.add(`${getClassNames(classNames.treeCaret)[0]}--leaf`);
    }
    row.appendChild(caret);

    const checkbox = document.createElement('span');
    addClassesToElement(checkbox, classNames.treeCheckbox);
    checkbox.setAttribute('aria-hidden', 'true');
    const checkboxBox = document.createElement('span');
    addClassesToElement(checkboxBox, classNames.treeCheckboxBox);
    checkbox.appendChild(checkboxBox);
    row.appendChild(checkbox);

    const label = document.createElement('span');
    addClassesToElement(label, classNames.treeLabel);
    setElementHtml(label, config.allowHTML, node.label);
    row.appendChild(label);

    const path = document.createElement('span');
    addClassesToElement(path, classNames.treePath);
    path.textContent = node.ancestorLabels.join(' / ');
    row.appendChild(path);

    node.rowEl = row;
    this.updateRow(node);

    return row;
  }

  private updateRow(node: TreeNode): void {
    const row = node.rowEl;
    if (!row) {
      return;
    }

    const { classNames } = this.choices.config;
    const state = this.model.getCheckState(node);

    row.setAttribute('aria-checked', CHECK_STATE_ARIA[state]);

    if (node.isBranch) {
      row.setAttribute('aria-expanded', this.model.isExpanded(node) ? 'true' : 'false');
    } else {
      row.removeAttribute('aria-expanded');
    }

    if (node.effectiveDisabled) {
      addClassesToElement(row, classNames.itemDisabled);
      removeClassesFromElement(row, classNames.itemSelectable);
      row.setAttribute('aria-disabled', 'true');
    } else {
      removeClassesFromElement(row, classNames.itemDisabled);
      addClassesToElement(row, classNames.itemSelectable);
      row.removeAttribute('aria-disabled');
    }

    row.setAttribute('title', node.path.map((pathNode) => pathNode.label).join(' / '));

    const labelEl = row.querySelector<HTMLElement>(`.${getClassNames(classNames.treeLabel).join('.')}`);
    if (labelEl) {
      setElementHtml(labelEl, this.choices.config.allowHTML, node.label);
    }

    const pathEl = row.querySelector<HTMLElement>(`.${getClassNames(classNames.treePath).join('.')}`);
    if (pathEl) {
      pathEl.textContent = node.ancestorLabels.join(' / ');
    }
  }
}
