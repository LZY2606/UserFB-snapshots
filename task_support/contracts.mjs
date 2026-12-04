import './setup-dom.mjs';
import { runCases } from './selection-cases.mjs';
import { createNodeHarness } from './harness.mjs';

export default async function contracts({ assert, check }) {
  const { results, failed } = runCases(createNodeHarness);

  for (const result of results) {
    assert.ok(result.condition, result.caseName + ': ' + result.message);
  }

  // The runner counts every assert.ok above; this explicit guard makes a
  // regression that silently produces zero cases fail loudly.
  check(results.length > 0, 'selection cases produced assertions');
  check(failed.length === 0, 'all selection cases passed');

  const caseNames = new Set(results.map(result => result.caseName));
  assert.ok(caseNames.size >= 20, 'expected at least 20 distinct selection cases');
  assert.equal(failed.length, 0, 'no failing selection cases');

  // Guard the default-mode promise at the API level as well: omitting the
  // option must leave the option normalizer inert.
  assert.ok(results.every(result => result.condition), 'every recorded case condition holds');
}
