// Demonstrates tRich(): whole-message candidate fallback across languages, reference closures,
// opaque slot objects and re-selection after missing resources are added.
//
// Run: node examples/rich-notice.mjs
import assert from 'node:assert/strict';
import i18next from '../src/index.js';
import { RichResolutionError } from '../src/rich.js';

// Slot functions turn the resolved children into opaque objects (here: a plain link descriptor).
// tRich never stringifies their return values and keeps the exact object reference in `parts`.
const slotCreated = [];
const linkSlot = (children, meta) => {
  const link = {
    $$opaque: 'link',
    href: `#/${meta.lng}/${meta.ns}/${meta.key}`,
    children,
  };
  slotCreated.push(link);
  return link;
};

const i18n = i18next.createInstance();
await i18n.init({
  lng: 'ru',
  fallbackLng: 'en',
  initAsync: false,
  resources: {
    ru: {
      translation: {
        item_few: '{{count}} товара',
        // Russian request count:3 selects notice_few (ru plural category "few"). The root
        // resource exists and is rich, but its closure references common:action which is
        // missing in ru — the whole Russian candidate is invalid, so the search moves on.
        notice_few: {
          $rich: [
            { text: 'У вас ' },
            { var: 'count' },
            { text: ' новых уведомления. ' },
            { ref: 'common:action' },
            { text: ' ' },
            { slot: 'link', children: [{ text: 'Открыть' }] },
          ],
        },
      },
      // ru.common exists but has no `action` key: the referenced sub-copy is genuinely missing.
      common: {
        note: { $rich: [{ text: 'Общая заметка' }] },
      },
    },
    en: {
      translation: {
        item_other: '{{count}} items',
        // English count:3 resolves to the "other" plural form; this candidate's whole closure
        // (including common:action) is complete, so the entire notice is returned in English.
        notice_other: {
          $rich: [
            { text: 'You have ' },
            { var: 'count' },
            { text: ' new notifications. ' },
            { ref: 'common:action' },
            { text: ' ' },
            { slot: 'link', children: [{ text: 'Open' }] },
          ],
        },
      },
      common: {
        action: { $rich: [{ text: 'View details' }] },
      },
    },
  },
});

const renderParts = (parts) =>
  parts
    .map((part) => (typeof part === 'string' ? part : `⟨opaque slot object ${JSON.stringify(part)}⟩`))
    .join('');

console.log('--- 1. ru request with a broken ru closure -> whole notice falls back to en ---');
const first = i18n.tRich('notice', {
  count: 3, // drives plural suffix selection (ru -> _few, en -> _other)
  values: { count: 3 }, // feeds the {var:'count'} node; independent from the selection count
  slots: { link: linkSlot },
});
console.log('usedLng      :', first.usedLng);
console.log('usedNS       :', first.usedNS);
console.log('exactUsedKey :', first.exactUsedKey);
console.log('rendered     :', renderParts(first.parts));
console.log('parts        :', JSON.stringify(first.parts, null, 2));

assert.equal(first.usedLng, 'en');
assert.equal(first.usedNS, 'translation');
assert.equal(first.exactUsedKey, 'notice_other');
assert.equal(first.parts.length, 2);
assert.equal(first.parts[0], 'You have 3 new notifications. View details ');
assert.ok(first.parts[1] === slotCreated[0], 'slot return keeps object identity in parts');
assert.deepEqual(slotCreated[0].children, ['Open']);
assert.deepEqual(slotCreated[0].href, '#/en/translation/notice_other');

console.log('\n--- 2. RichResolutionError lists every candidate tried, never returns the key ---');
try {
  i18n.tRich('does.not.exist', { slots: {} });
  throw new Error('expected RichResolutionError');
} catch (err) {
  assert.ok(err instanceof RichResolutionError);
  console.log(err.name, ':', err.message);
  console.log('attempts:', JSON.stringify(err.attempts, null, 2));
  assert.deepEqual(
    err.attempts.map((a) => `${a.lng}/${a.ns}/${a.key}:${a.reason}`),
    ['ru/translation/does.not.exist:not_found', 'en/translation/does.not.exist:not_found'],
  );
}

console.log('\n--- 3. The missing ru dependency is added -> the next call selects ru again ---');
i18n.addResource('ru', 'common', 'action', { $rich: [{ text: 'Подробнее' }] });
const second = i18n.tRich('notice', {
  count: 3,
  values: { count: 3 },
  slots: { link: linkSlot },
});
console.log('usedLng      :', second.usedLng);
console.log('exactUsedKey :', second.exactUsedKey);
console.log('rendered     :', renderParts(second.parts));
assert.equal(second.usedLng, 'ru');
assert.equal(second.exactUsedKey, 'notice_few');
assert.equal(second.parts[0], 'У вас 3 новых уведомления. Подробнее ');
assert.ok(second.parts[1] === slotCreated[1], 'the ru slot object is a fresh opaque return');
assert.deepEqual(slotCreated[1].href, '#/ru/translation/notice_few');

console.log('\n--- 4. fixed.rich and cloneInstance keep their own language binding ---');
const fixedEn = i18n.getFixedT('en');
assert.equal(typeof fixedEn.rich, 'function');
assert.equal(fixedEn('item', { count: 3 }), '3 items'); // plain t() unchanged
const viaFixedEn = fixedEn.rich('notice', { count: 3, values: { count: 3 }, slots: { link: linkSlot } });
assert.equal(viaFixedEn.usedLng, 'en');
assert.equal(viaFixedEn.exactUsedKey, 'notice_other');

const clone = i18n.cloneInstance({ lng: 'en' });
assert.equal(i18n.language, 'ru', 'the parent instance keeps ru');
assert.equal(clone.language, 'en', 'the clone uses its own lng option');
assert.equal(clone.t('item', { count: 3 }), '3 items');
const viaClone = clone.tRich('notice', { count: 3, values: { count: 3 }, slots: { link: linkSlot } });
assert.equal(viaClone.usedLng, 'en');
const cloneFixedRu = clone.getFixedT('ru');
const viaCloneFixedRu = cloneFixedRu.rich('notice', { count: 3, values: { count: 3 }, slots: { link: linkSlot } });
assert.equal(viaCloneFixedRu.usedLng, 'ru');
assert.equal(viaCloneFixedRu.exactUsedKey, 'notice_few');

console.log('plain t ru   :', i18n.t('item', { count: 3 }));
console.log('fixedEn t    :', fixedEn('item', { count: 3 }));
console.log('clone t      :', clone.t('item', { count: 3 }));
console.log('fixedEn.rich :', viaFixedEn.usedLng, viaFixedEn.exactUsedKey);
console.log('clone.tRich  :', viaClone.usedLng, viaClone.exactUsedKey);
console.log('clone fixed ru.rich:', viaCloneFixedRu.usedLng, viaCloneFixedRu.exactUsedKey);

console.log('\nEXAMPLE_OK ru->en whole fallback, slot identity/args, reselect, fixed/clone parity');
