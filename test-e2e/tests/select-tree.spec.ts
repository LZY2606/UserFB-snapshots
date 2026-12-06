import { expect, type Page } from '@playwright/test';
import { test } from '../bundle-test';

const { describe } = test;

const testUrl = '/test/select-tree/index.html';
const hookId = 'tree-main';

const hook = (page: Page) => page.getByTestId(hookId);
const treeRow = (page: Page, nodeId: string) => hook(page).locator(`.choices__tree-node[data-tree-node="${nodeId}"]`);
const treeSearch = (page: Page) => hook(page).locator('input[type="search"]');

const openTreeDropdown = async (page: Page): Promise<void> => {
  await hook(page).locator('.choices').first().click();
  await expect(page.locator('.choices__list--dropdown.is-active')).toBeVisible();
};

const getTreeValues = (page: Page): Promise<string[]> =>
  page.evaluate(() =>
    (window as unknown as { treeChoices: { getValue: (v?: boolean) => string[] } }).treeChoices.getValue(true),
  );

const getNativeValues = (page: Page): Promise<string[]> =>
  page.$eval('#choices-tree', (element) =>
    Array.from((element as HTMLSelectElement).selectedOptions).map((option) => option.value),
  );

describe(`Choices - tree multi-select`, () => {
  test.beforeEach(async ({ page, bundle }) => {
    if (bundle) {
      await page.route('**/assets/scripts/choices.js', (route) => route.continue({ url: bundle }));
      await page.route('**/assets/scripts/choices.min.js', (route) => route.continue({ url: bundle }));
    }

    await page.goto(testUrl);
    await expect
      .poll(() =>
        page.evaluate(() => typeof (window as unknown as { treeChoices?: unknown }).treeChoices !== 'undefined'),
      )
      .toBe(true);
    await hook(page).scrollIntoViewIfNeeded();
  });

  test('renders a three-level tree with ARIA hierarchy, duplicate labels and a disabled subtree', async ({ page }) => {
    await expect(treeRow(page, 'north-america')).toHaveAttribute('role', 'treeitem');
    await expect(treeRow(page, 'north-america')).toHaveAttribute('aria-level', '1');
    await expect(treeRow(page, 'united-states')).toHaveAttribute('aria-level', '2');
    await expect(treeRow(page, 'chicago-il')).toHaveAttribute('aria-level', '3');

    await expect(treeRow(page, 'north-america')).toHaveAttribute('aria-expanded', 'true');
    await expect(treeRow(page, 'chicago-il')).not.toHaveAttribute('aria-expanded');
    await expect(treeRow(page, 'chicago-il')).toHaveAttribute('aria-checked', 'true');
    // Germany starts mixed: Berlin selected, Hamburg off, Munich disabled/excluded.
    await expect(treeRow(page, 'germany')).toHaveAttribute('aria-checked', 'mixed');

    await expect(treeRow(page, 'munich')).toHaveAttribute('aria-disabled', 'true');
    await expect(treeRow(page, 'archive')).toHaveAttribute('aria-disabled', 'true');
    await expect(treeRow(page, 'old-town-a')).toHaveAttribute('aria-disabled', 'true');
    await expect(treeRow(page, 'berlin')).not.toHaveAttribute('aria-disabled');

    // Repeated labels are rendered as distinct nodes.
    await expect(treeRow(page, 'springfield-il').locator('.choices__tree-label')).toHaveText('Springfield');
    await expect(treeRow(page, 'springfield-or').locator('.choices__tree-label')).toHaveText('Springfield');
    await expect(treeRow(page, 'central-one').locator('.choices__tree-label')).toHaveText('Central');
    await expect(treeRow(page, 'central-two').locator('.choices__tree-label')).toHaveText('Central');
    await expect(treeRow(page, 'central-hub-one').locator('.choices__tree-label')).toHaveText('Central Hub');
    await expect(treeRow(page, 'central-hub-two').locator('.choices__tree-label')).toHaveText('Central Hub');

    expect(await getTreeValues(page)).toEqual(['chicago-il', 'berlin']);
    expect(await getNativeValues(page)).toEqual(['chicago-il', 'berlin']);

    const oldOptionDisabled = await page.$eval(
      '#choices-tree option[value="old-town-a"]',
      (option) => (option as HTMLOptionElement).disabled,
    );
    expect(oldOptionDisabled).toBe(true);
  });

  test('clicking a mixed branch selects every selectable leaf and syncs the native select', async ({ page }) => {
    await openTreeDropdown(page);

    await treeRow(page, 'united-states').click();

    await expect(treeRow(page, 'united-states')).toHaveAttribute('aria-checked', 'true');
    await expect(treeRow(page, 'north-america')).toHaveAttribute('aria-checked', 'mixed');
    await expect(hook(page).getByTestId('tree-values')).toContainText('springfield-il');
    await expect(hook(page).getByTestId('tree-values')).toContainText('portland-or');

    const values = await getTreeValues(page);
    expect(values.sort()).toEqual(['berlin', 'chicago-il', 'portland-or', 'springfield-il', 'springfield-or'].sort());

    const native = await getNativeValues(page);
    expect(native.sort()).toEqual(['berlin', 'chicago-il', 'portland-or', 'springfield-il', 'springfield-or'].sort());
    expect(native).not.toContain('munich');
    await expect(treeRow(page, 'munich')).toHaveAttribute('aria-checked', 'false');

    // Clicking the now-checked branch again clears its selectable leaves.
    await treeRow(page, 'united-states').click();
    await expect(treeRow(page, 'united-states')).toHaveAttribute('aria-checked', 'false');
    expect(await getTreeValues(page)).toEqual(['berlin']);
  });

  test('disabled branches and disabled leaves cannot be toggled', async ({ page }) => {
    await openTreeDropdown(page);

    await treeRow(page, 'archive').click();
    await treeRow(page, 'archive-legacy').click();
    await treeRow(page, 'old-town-a').click();
    await treeRow(page, 'munich').click();

    expect(await getTreeValues(page)).toEqual(['chicago-il', 'berlin']);
    expect(await getNativeValues(page)).toEqual(['chicago-il', 'berlin']);
    await expect(treeRow(page, 'archive')).toHaveAttribute('aria-checked', 'false');
    await expect(treeRow(page, 'munich')).toHaveAttribute('aria-checked', 'false');
  });

  test('arrow keys traverse visible nodes and Space toggles the cursor node', async ({ page }) => {
    await openTreeDropdown(page);
    await treeSearch(page).focus();

    await treeSearch(page).press('ArrowDown');
    await expect(treeRow(page, 'north-america')).not.toHaveClass(/is-highlighted/);
    await expect(treeRow(page, 'united-states')).toHaveClass(/is-highlighted/);

    await treeSearch(page).press('ArrowRight');
    await expect(treeRow(page, 'springfield-il')).toHaveClass(/is-highlighted/);

    await treeSearch(page).press('Space');
    await expect(treeRow(page, 'springfield-il')).toHaveAttribute('aria-checked', 'true');
    expect(await getTreeValues(page)).toContain('springfield-il');

    // Left from a leaf moves to its parent; Left again collapses the branch.
    await treeSearch(page).press('ArrowLeft');
    await expect(treeRow(page, 'united-states')).toHaveClass(/is-highlighted/);
    await treeSearch(page).press('ArrowLeft');
    await expect(treeRow(page, 'united-states')).toHaveAttribute('aria-expanded', 'false');
    await expect(treeRow(page, 'springfield-il')).toHaveCount(0);

    // Right expands again and moves into the first child.
    await treeSearch(page).press('ArrowRight');
    await expect(treeRow(page, 'united-states')).toHaveAttribute('aria-expanded', 'true');
  });

  test('search reveals full ancestor paths and scopes branch actions to matches', async ({ page }) => {
    await openTreeDropdown(page);
    await treeSearch(page).fill('Springfield');

    await expect(treeRow(page, 'springfield-il')).toBeVisible();
    await expect(treeRow(page, 'springfield-or')).toBeVisible();
    await expect(treeRow(page, 'springfield-il').locator('.choices__tree-path')).toHaveText(
      'North America / United States',
    );

    const visibleIds = await page.evaluate(() =>
      Array.from(document.querySelectorAll('[data-test-hook="tree-main"] .choices__tree-node')).map((element) =>
        element.getAttribute('data-tree-node'),
      ),
    );
    expect(visibleIds).toEqual(['north-america', 'united-states', 'springfield-il', 'springfield-or']);

    // Checking US inside the filter only affects the two matching Springfields.
    await treeRow(page, 'united-states').click();
    expect((await getTreeValues(page)).sort()).toEqual(
      ['berlin', 'chicago-il', 'springfield-il', 'springfield-or'].sort(),
    );
    await expect(treeRow(page, 'united-states')).toHaveAttribute('aria-checked', 'true');

    // Clearing the search recomputes mixed state over the full tree.
    await treeSearch(page).fill('');
    await expect(treeRow(page, 'united-states')).toHaveAttribute('aria-checked', 'mixed');
    await expect(treeRow(page, 'springfield-il')).toHaveCount(1);
  });

  test('expand/collapse controls and form reset keep or restore the selection', async ({ page }) => {
    await openTreeDropdown(page);
    await treeRow(page, 'toronto').click();
    expect(await getTreeValues(page)).toContain('toronto');

    // Dismiss the dropdown so the page-level controls below the widget are clickable.
    await treeSearch(page).press('Escape');
    await expect(page.locator('.choices__list--dropdown')).toBeHidden();

    await hook(page).getByRole('button', { name: 'Collapse all' }).click();
    await expect(treeRow(page, 'germany')).toHaveCount(0);
    // Collapsing is presentation-only: the selected leaf stays submitted.
    expect(await getTreeValues(page)).toContain('toronto');

    await hook(page).getByRole('button', { name: 'Expand all' }).click();
    await expect(treeRow(page, 'germany')).toHaveCount(1);

    await hook(page).getByRole('button', { name: 'Reset form' }).click();
    await expect.poll(() => getTreeValues(page), { timeout: 5000 }).toEqual(['chicago-il', 'berlin']);
    expect(await getNativeValues(page)).toEqual(['chicago-il', 'berlin']);
  });
});
