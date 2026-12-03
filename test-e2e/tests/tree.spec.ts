import { expect, type Page } from '@playwright/test';
import { test } from '../bundle-test';

const TREE_URL = '/test/tree/index.html';

type TreeInstance = { getValue: (valueOnly?: boolean) => string[] };
type TreeInstanceMap = Record<string, TreeInstance>;

// The demo page exposes its instances on window.__treeInstances for assertions.
const getTreeValues = (page: Page, instanceName: string): Promise<string[]> =>
  page.evaluate((name) => {
    const instances = (window as unknown as Record<string, TreeInstanceMap>).__treeInstances;

    return instances[name].getValue(true);
  }, instanceName);

interface TreePage {
  page: Page;
  group: ReturnType<Page['getByTestId']>;
  wrapper: ReturnType<Page['locator']>;
  input: ReturnType<Page['locator']>;
  dropdown: ReturnType<Page['locator']>;
  row: (key: string) => ReturnType<Page['locator']>;
  values: () => Promise<string[]>;
}

async function openTreePage(page: Page, bundle: string | undefined): Promise<TreePage> {
  if (bundle) {
    await page.route('/assets/scripts/choices.js', (route) => route.continue({ url: bundle }));
    await page.route('/assets/scripts/choices.min.js', (route) => route.continue({ url: bundle }));
  }

  await page.goto(TREE_URL);

  const group = page.getByTestId('tree-three-level');
  const wrapper = group.locator('.choices').first();
  const input = group.locator('input[type="search"]');
  const dropdown = group.locator('.choices__list.choices__list--dropdown');

  await expect
    .poll(async () =>
      page.evaluate(() => Boolean((window as unknown as Record<string, TreeInstanceMap>).__treeInstances?.three)),
    )
    .toBe(true);

  return {
    page,
    group,
    wrapper,
    input,
    dropdown,
    row: (key: string) => dropdown.locator(`[data-tree-key="${key}"]`),
    values: () => getTreeValues(page, 'three'),
  };
}

test.describe('Choices tree multi-select page', () => {
  test.beforeEach(() => {
    test.setTimeout(60000);
  });

  test('renders a three-level ARIA tree with duplicate labels and disabled nodes', async ({ page, bundle }) => {
    const tree = await openTreePage(page, bundle);

    // The dropdown list uses the tree role with treeitem rows and levels.
    await expect(tree.dropdown.locator('[role="tree"]')).toHaveCount(1);
    await expect(tree.row('northwind')).toHaveAttribute('aria-level', '1');
    await expect(tree.row('northwind')).toHaveAttribute('aria-expanded', 'true');
    await expect(tree.row('engineering')).toHaveAttribute('aria-level', '2');
    await expect(tree.row('eng-frontend')).toHaveAttribute('aria-level', '3');
    await expect(tree.row('eng-frontend')).toHaveAttribute('aria-checked', 'false');

    // Every leaf exposes its full ancestor path.
    await expect(tree.row('eng-frontend').locator('.choices__tree-path')).toHaveText('Northwind / Engineering');

    // Four nodes carry the duplicate label "Design" (branches and leaves, distinct keys).
    const designKeys = await tree.dropdown
      .locator('[data-tree-node]')
      .evaluateAll((nodes) =>
        nodes
          .filter((node) => node.querySelector('.choices__tree-label')?.textContent === 'Design')
          .map((node) => (node as HTMLElement).dataset.treeKey),
      );
    expect(designKeys.sort()).toEqual(['design-dept', 'dup-design-branch', 'dup-design-child', 'dup-design-leaf']);

    // Disabled leaf and fully disabled branch subtree are marked up.
    await expect(tree.row('eng-qa')).toHaveAttribute('aria-disabled', 'true');
    await expect(tree.row('eng-qa')).not.toHaveAttribute('data-tree-selectable');
    await expect(tree.row('archived-dept')).toHaveAttribute('aria-disabled', 'true');
    await expect(tree.row('archived-a')).toHaveAttribute('aria-disabled', 'true');
    await expect(tree.row('archived-dept')).not.toHaveAttribute('data-tree-selectable');

    // Only leaves contribute native option values; there are 12 leaves.
    const optionValues = await tree.group
      .locator('select')
      .locator('option')
      .evaluateAll((options) => options.map((option) => (option as HTMLOptionElement).value));
    expect(optionValues).toHaveLength(12);
    expect(optionValues).not.toContain('northwind');
    expect(optionValues).not.toContain('engineering');

    // The dedicated duplicate-labels instance has three leaves named "Red".
    const duplicateKeys = await page
      .getByTestId('tree-duplicate-labels')
      .locator('[data-tree-node]')
      .evaluateAll((nodes) =>
        nodes
          .filter((node) => node.querySelector('.choices__tree-label')?.textContent === 'Red')
          .map((node) => (node as HTMLElement).dataset.treeKey),
      );
    expect(duplicateKeys.sort()).toEqual(['red-apparel', 'red-color', 'red-flat']);

    // The disabled-subtree instance marks the suspended branch and its descendants.
    const disabledGroup = page.getByTestId('tree-disabled-subtree');
    await expect(disabledGroup.locator('[data-tree-key="suspended-branch"]')).toHaveAttribute('aria-disabled', 'true');
    await expect(disabledGroup.locator('[data-tree-key="suspended-1"]')).toHaveAttribute('aria-disabled', 'true');
  });

  test('branch click batch-selects selectable leaves with mixed states and skips disabled', async ({
    page,
    bundle,
  }) => {
    const tree = await openTreePage(page, bundle);
    await tree.wrapper.click();
    await expect(tree.dropdown).toBeVisible();

    // One leaf is pre-selected from tree data ("Design" under Other Divisions).
    await expect(tree.group.locator('.choices__list--multiple .choices__item')).toHaveCount(1);
    expect(await tree.values()).toEqual(['design-dup-leaf']);

    // Clicking Engineering selects its two enabled leaves only; QA stays disabled.
    await tree.row('engineering').click();

    expect(await tree.values()).toEqual(['design-dup-leaf', 'frontend', 'backend']);
    await expect(tree.row('engineering')).toHaveAttribute('data-tree-state', 'checked');
    await expect(tree.row('engineering')).toHaveAttribute('aria-checked', 'true');
    await expect(tree.row('northwind')).toHaveAttribute('data-tree-state', 'mixed');
    await expect(tree.row('northwind')).toHaveAttribute('aria-checked', 'mixed');
    await expect(tree.row('eng-qa')).toHaveAttribute('data-tree-state', 'unchecked');

    const selectedOptions = await tree.group
      .locator('select')
      .evaluate((select) => Array.from((select as HTMLSelectElement).selectedOptions).map((o) => o.value));
    expect(selectedOptions.sort()).toEqual(['backend', 'design-dup-leaf', 'frontend']);

    // Clicking the disabled QA leaf and the disabled Archived branch changes nothing.
    await tree.row('eng-qa').click({ force: true });
    await tree.row('archived-dept').click({ force: true });
    expect(await tree.values()).toEqual(['design-dup-leaf', 'frontend', 'backend']);

    // Clicking Engineering again clears its selectable leaves.
    await tree.row('engineering').click();
    expect(await tree.values()).toEqual(['design-dup-leaf']);
    await expect(tree.row('engineering')).toHaveAttribute('data-tree-state', 'unchecked');
    await expect(tree.row('northwind')).toHaveAttribute('data-tree-state', 'unchecked');
  });

  test('search shows ancestor paths and branch toggle is scoped to matching leaves', async ({ page, bundle }) => {
    const tree = await openTreePage(page, bundle);
    await tree.wrapper.click();
    await expect(tree.dropdown).toBeVisible();

    await tree.input.fill('frontend');
    await expect(tree.row('eng-frontend')).toBeVisible();

    // Filtered view keeps the ancestor chain and shows the full path.
    await expect(tree.dropdown.locator('[data-tree-node]')).toHaveCount(3);
    await expect(tree.row('eng-frontend').locator('.choices__tree-path')).toHaveText('Northwind / Engineering');

    // Search alone does not select ancestors or leaves.
    expect(await tree.values()).toEqual(['design-dup-leaf']);
    await expect(tree.row('engineering')).toHaveAttribute('data-tree-state', 'unchecked');

    // Toggling the branch in the filtered result affects only the matching leaf.
    await tree.row('engineering').click();
    expect(await tree.values()).toEqual(['design-dup-leaf', 'frontend']);
    await expect(tree.row('engineering')).toHaveAttribute('data-tree-state', 'checked');

    // The non-matching backend leaf was not selected.
    const backendSelected = await tree.group
      .locator('select option[value="backend"]')
      .evaluate((option) => (option as HTMLOptionElement).selected);
    expect(backendSelected).toBe(false);

    // Selected tags survive searching.
    await expect(tree.group.locator('.choices__list--multiple')).toContainText('Frontend');

    // Clearing the search restores the full tree and recomputes mixed state.
    await tree.input.fill('');
    await expect(tree.dropdown.locator('[data-tree-node]')).toHaveCount(19);
    await expect(tree.row('engineering')).toHaveAttribute('data-tree-state', 'mixed');

    // Completing the branch over the full tree selects the remaining enabled leaf.
    await tree.row('engineering').click();
    expect(await tree.values()).toEqual(['design-dup-leaf', 'frontend', 'backend']);
    await expect(tree.row('engineering')).toHaveAttribute('data-tree-state', 'checked');
  });

  test('keyboard arrows traverse visible rows and Space toggles', async ({ page, bundle }) => {
    const tree = await openTreePage(page, bundle);
    await tree.wrapper.click();
    await expect(tree.dropdown).toBeVisible();
    await tree.input.focus();

    await tree.input.press('ArrowDown');
    await expect(tree.row('northwind')).toHaveClass(/is-highlighted/);
    await tree.input.press('ArrowDown');
    await expect(tree.row('engineering')).toHaveClass(/is-highlighted/);
    await tree.input.press('ArrowDown');
    await expect(tree.row('eng-frontend')).toHaveClass(/is-highlighted/);

    await tree.input.press('Space');
    expect(await tree.values()).toContain('frontend');
    await expect(tree.row('eng-frontend')).toHaveAttribute('data-tree-state', 'checked');

    // ArrowUp moves back to Engineering; Left collapses it and hides the leaf.
    await tree.input.press('ArrowUp');
    await expect(tree.row('engineering')).toHaveClass(/is-highlighted/);
    await tree.input.press('ArrowLeft');
    await expect(tree.row('engineering')).toHaveAttribute('aria-expanded', 'false');
    await expect(tree.row('eng-frontend')).toHaveCount(0);

    // Right expands again.
    await tree.input.press('ArrowRight');
    await expect(tree.row('engineering')).toHaveAttribute('aria-expanded', 'true');
    await expect(tree.row('eng-frontend')).toBeVisible();
  });

  test('form submit serialises the leaf values through the native select', async ({ page, bundle }) => {
    const tree = await openTreePage(page, bundle);
    await tree.wrapper.click();
    await expect(tree.dropdown).toBeVisible();

    await tree.row('design-dept').click();
    expect(await tree.values()).toEqual(['design-dup-leaf', 'web-design', 'brand-design']);

    await page.getByTestId('tree-submit').click();
    await expect(page.getByTestId('tree-output')).toContainText('FORM DATA');
    await expect(page.getByTestId('tree-output')).toContainText('design-dup-leaf');
    await expect(page.getByTestId('tree-output')).toContainText('web-design');
    await expect(page.getByTestId('tree-output')).toContainText('brand-design');
  });

  test('disabled subtree instance rejects batch activation', async ({ page, bundle }) => {
    await openTreePage(page, bundle);
    const group = page.getByTestId('tree-disabled-subtree');
    const wrapper = group.locator('.choices').first();
    const dropdown = group.locator('.choices__list.choices__list--dropdown');
    await wrapper.click();
    await expect(dropdown).toBeVisible();

    await dropdown.locator('[data-tree-key="suspended-branch"]').click({ force: true });
    expect(await getTreeValues(page, 'disabled')).toEqual([]);

    await dropdown.locator('[data-tree-key="available-leaf"]').click();
    expect(await getTreeValues(page, 'disabled')).toEqual(['available']);
  });
});
