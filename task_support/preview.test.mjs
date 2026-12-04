import assert from 'node:assert/strict';
import i18next from '../src/i18next.js';
import {createAppInstance, rows as appRows} from '../app/session.js';
import {createPreview} from '../app/preview.js';

const own = (object, key) => Object.prototype.hasOwnProperty.call(object, key);

async function makeInstance(resources, extra = {}) {
  const i18n = i18next.createInstance();
  await i18n.init({
    initAsync: false,
    lng: 'de-CH',
    fallbackLng: 'en',
    ns: ['catalog', 'common'],
    defaultNS: 'catalog',
    fallbackNS: 'common',
    keySeparator: false,
    resources,
    ...extra,
  });
  return i18n;
}

// Every preview text must stay what an uncached, plain t() returns for the same row.
function matchesPlainT(equal, i18n, rows, snapshot) {
  rows.forEach((row, index) => equal(snapshot[index].text, i18n.t(row.key, row.options)));
}

export default async function run(caseOf) {
  await caseOf('nested_counts', async ({ equal, deepEqual, ok }) => {
    const resources = {
      'de-CH': { catalog: {}, common: {} },
      en: {
        catalog: {
          root: 'R:$t(branch, {"count": {{n}}})',
          branch_one: 'one[$t(leaf, {"count": {{deep}}})]',
          branch_other: 'other[$t(leaf, {"count": {{deep}}})]',
          leaf_one: '{{count}}L',
          leaf_other: '{{count}}L+',
          other: 'Independent',
        },
        common: {},
      },
    };
    const i18n = await makeInstance(resources);
    // two rows nested several levels deep, each level choosing a different plural branch
    const rows = [
      { id: 'a', key: 'root', options: { n: 1, deep: 2 } },
      { id: 'b', key: 'root', options: { n: 2, deep: 1 } },
      { id: 'plain', key: 'other', options: {} },
    ];
    const preview = createPreview(i18n, rows);
    const first = preview.snapshot();
    matchesPlainT(equal, i18n, rows, first);

    // count how often the unrelated row is handed to the production translator
    const translator = i18n.translator;
    const originalTranslate = translator.translate;
    let plainTranslations = 0;
    Object.defineProperty(translator, 'translate', {
      configurable: true,
      value: function (key, opts) {
        if (key === 'other') plainTranslations++;
        return originalTranslate.call(this, key, opts);
      },
    });
    try {
      preview.edit({ lng: 'de-CH', ns: 'catalog', key: 'branch_one', value: 'ein[$t(leaf, {"count": {{deep}}})]' });
      equal(plainTranslations, 0, 'unrelated row was not translated again');
    } finally {
      delete translator.translate;
    }

    equal(first[0].text, 'R:one[2L+]');
    equal(first[1].text, 'R:other[1L]');
    equal(first[2].text, i18n.t('other'));

    // root -> branch -> leaf, with the count each call used in the node
    equal(first[0].trace.key, 'root');
    equal(first[0].trace.count, null);
    equal(first[0].trace.usedLng, 'en');
    equal(first[0].trace.text, 'R:one[2L+]');
    equal(first[0].trace.children.length, 1);
    equal(first[0].trace.children[0].key, 'branch');
    equal(first[0].trace.children[0].count, 1);
    equal(first[0].trace.children[0].exactUsedKey, 'branch_one');
    equal(first[0].trace.children[0].text, 'one[2L+]');
    equal(first[0].trace.children[0].children[0].key, 'leaf');
    equal(first[0].trace.children[0].children[0].count, 2);
    equal(first[0].trace.children[0].children[0].exactUsedKey, 'leaf_other');
    equal(first[0].trace.children[0].children[0].text, '2L+');

    equal(first[1].trace.children[0].exactUsedKey, 'branch_other');
    equal(first[1].trace.children[0].children[0].exactUsedKey, 'leaf_one');

    // only the row whose branch was hit is recomputed
    const edited = preview.edit({ lng: 'de-CH', ns: 'catalog', key: 'branch_one', value: 'ein[$t(leaf, {"count": {{deep}}})]' });
    deepEqual(edited.changed, ['a']);
    matchesPlainT(equal, i18n, rows, edited.snapshot);
    equal(edited.snapshot[0].text, 'R:ein[2L+]');
    equal(edited.snapshot[0].trace.usedLng, 'en');
    equal(edited.snapshot[0].trace.children[0].usedLng, 'de-CH');
    equal(edited.snapshot[0].trace.children[0].children[0].usedLng, 'en');
    equal(edited.snapshot[2], first[2], 'untouched row keeps its object');

    // leaf_other was read by both rows: a's count 2 hit the en form, b probed (and missed)
    // de-CH leaf_other before falling back to en/leaf_one, so a new de-CH value now wins for b
    const leaf = preview.edit({ lng: 'de-CH', ns: 'catalog', key: 'leaf_other', value: '{{count}}L#' });
    deepEqual(leaf.changed, ['a', 'b']);
    matchesPlainT(equal, i18n, rows, leaf.snapshot);
    equal(leaf.snapshot[0].text, 'R:ein[2L#]');
    equal(leaf.snapshot[1].text, 'R:other[1L#]');
    equal(leaf.snapshot[0].trace.children[0].children[0].usedLng, 'de-CH');
    equal(leaf.snapshot[0].trace.children[0].children[0].exactUsedKey, 'leaf_other');
    equal(leaf.snapshot[1].trace.children[0].children[0].usedLng, 'de-CH');
    equal(leaf.snapshot[1].trace.children[0].children[0].exactUsedKey, 'leaf_other');

    // leaf_one was not read for row a (count 2 took leaf_other first): no missed dependency
    const one = preview.edit({ lng: 'de-CH', ns: 'catalog', key: 'leaf_one', value: '{{count}}Eins' });
    deepEqual(one.changed, ['b']);
    matchesPlainT(equal, i18n, rows, one.snapshot);
    equal(one.snapshot[0], leaf.snapshot[0]);
    equal(one.snapshot[1].text, 'R:other[1Eins]');
    ok(own(i18n.translator, 'translate') === false, 'instrumentation removed');
  });

  await caseOf('negative_branch', async ({ equal, deepEqual, ok }) => {
    const resources = {
      'de-CH': { catalog: {} },
      en: { catalog: { item_one: '{{count}} item', item_other: '{{count}} items' } },
    };
    const i18n = await makeInstance(resources, { fallbackNS: false });
    // -2 selects "other" for en and de-CH; -1 would select "one"
    const rows = [{ id: 'negative', key: 'item', options: { count: -2 } }, { id: 'missing', key: 'absent', options: { count: -2 } }];
    const preview = createPreview(i18n, rows);
    const first = preview.snapshot();
    matchesPlainT(equal, i18n, rows, first);
    equal(first[0].text, '-2 items');
    equal(i18n.t('item', { count: -2 }), '-2 items');
    equal(first[0].trace.count, -2);
    equal(first[0].trace.usedLng, 'en');
    equal(first[0].trace.exactUsedKey, 'item_other');
    equal(first[0].trace.text, '-2 items');

    // a message with no hit keeps the body t() produced and reports no source
    equal(first[1].text, i18n.t('absent', { count: -2 }));
    equal(first[1].text, 'absent');
    equal(first[1].trace.usedLng, null);
    equal(first[1].trace.usedNS, null);
    equal(first[1].trace.exactUsedKey, null);
    equal(first[1].trace.count, -2);

    const edited = preview.edit({ lng: 'de-CH', ns: 'catalog', key: 'item_other', value: '{{count}} Artikel' });
    deepEqual(edited.changed, ['negative']);
    matchesPlainT(equal, i18n, rows, edited.snapshot);
    equal(edited.snapshot[0].text, '-2 Artikel');
    equal(i18n.t('item', { count: -2 }), '-2 Artikel');
    equal(edited.snapshot[0].trace.usedLng, 'de-CH');
    equal(edited.snapshot[1], first[1], 'missing row untouched');
    ok(edited.snapshot[1].trace.children.length === 0);
  });

  await caseOf('namespace', async ({ equal, deepEqual, ok }) => {
    const resources = {
      'de-CH': { catalog: {}, common: {} },
      en: { catalog: { root: 'Wrap: $t(help)' }, common: { help: 'Help' } },
    };
    const i18n = await makeInstance(resources);
    const rows = [
      { id: 'help', key: 'help', options: {} },
      { id: 'nested', key: 'root', options: {} },
      { id: 'missing', key: 'nowhere', options: {} },
    ];
    const preview = createPreview(i18n, rows);
    const first = preview.snapshot();
    matchesPlainT(equal, i18n, rows, first);
    equal(first[0].text, 'Help');
    equal(first[0].trace.usedLng, 'en');
    equal(first[0].trace.usedNS, 'common');
    equal(first[0].trace.exactUsedKey, 'help');
    equal(first[1].text, 'Wrap: Help');
    equal(first[1].trace.usedNS, 'catalog');
    equal(first[1].trace.children[0].usedNS, 'common');
    equal(first[1].trace.children[0].usedLng, 'en');
    equal(first[2].trace.usedLng, null);
    equal(first[2].trace.usedNS, null);
    equal(first[2].trace.text, 'nowhere');

    // a missing catalog candidate ahead of the namespace fallback becomes the hit
    const edited = preview.edit({ lng: 'de-CH', ns: 'catalog', key: 'help', value: 'Hilfe' });
    deepEqual(edited.changed, ['help', 'nested']);
    matchesPlainT(equal, i18n, rows, edited.snapshot);
    equal(edited.snapshot[0].text, 'Hilfe');
    equal(edited.snapshot[0].trace.usedNS, 'catalog');
    equal(edited.snapshot[0].trace.usedLng, 'de-CH');
    equal(edited.snapshot[1].text, 'Wrap: Hilfe');
    equal(edited.snapshot[1].trace.children[0].usedNS, 'catalog');
    equal(edited.snapshot[1].trace.children[0].usedLng, 'de-CH');
    equal(edited.snapshot[2], first[2]);

    // the common fallback was only a candidate before, so editing it no longer matters
    const fallback = preview.edit({ lng: 'de-CH', ns: 'common', key: 'help', value: 'Hilfe (common)' });
    deepEqual(fallback.changed, []);
    matchesPlainT(equal, i18n, rows, fallback.snapshot);
    equal(fallback.snapshot[0], edited.snapshot[0], 'both rows keep their object');
    ok(fallback.snapshot[0].text === 'Hilfe');
  });

  await caseOf('repeated', async ({ equal, deepEqual, ok }) => {
    const resources = {
      'de-CH': { catalog: {} },
      en: { catalog: { twice: '$t(item, {"count": {{n}}}) + $t(item, {"count": {{n}}})', item_one: '{{count}} item', item_other: '{{count}} items', other: 'Independent' } },
    };
    const i18n = await makeInstance(resources, { fallbackNS: false });
    const rows = [{ id: 'twice', key: 'twice', options: { n: 2 } }, { id: 'other', key: 'other', options: {} }];
    const preview = createPreview(i18n, rows);
    const first = preview.snapshot();
    matchesPlainT(equal, i18n, rows, first);
    equal(first[0].text, '2 items + 2 items');
    equal(first[0].trace.children.length, 2, 'each nested message is its own node');
    equal(first[0].trace.children[0].key, 'item');
    equal(first[0].trace.children[0].exactUsedKey, 'item_other');
    equal(first[0].trace.children[0].text, '2 items');
    equal(first[0].trace.children[1].key, 'item');
    equal(first[0].trace.children[1].exactUsedKey, 'item_other');
    equal(first[0].trace.children[1].text, '2 items');
    equal(first[1].text, 'Independent');

    const edited = preview.edit({ lng: 'de-CH', ns: 'catalog', key: 'item_other', value: '{{count}} Artikel' });
    deepEqual(edited.changed, ['twice']);
    matchesPlainT(equal, i18n, rows, edited.snapshot);
    equal(edited.snapshot[0].text, '2 Artikel + 2 Artikel');
    equal(i18n.t('twice', { n: 2 }), '2 Artikel + 2 Artikel');
    equal(edited.snapshot[0].trace.children.length, 2);
    equal(edited.snapshot[0].trace.children[0].usedLng, 'de-CH');
    equal(edited.snapshot[0].trace.children[1].usedLng, 'de-CH');
    equal(edited.snapshot[0].trace.children[0].text, '2 Artikel');
    equal(edited.snapshot[0].trace.children[1].text, '2 Artikel');
    equal(edited.snapshot[1], first[1]);
    ok(edited.snapshot[0].trace.usedLng === 'en');
  });

  await caseOf('edge_replacement', async ({ equal, deepEqual, ok }) => {
    const i18n = await createAppInstance();
    const preview = createPreview(i18n, appRows);
    const first = preview.snapshot();
    matchesPlainT(equal, i18n, appRows, first);
    equal(first[0].text, 'Basket: 2 items');
    equal(first[0].trace.usedLng, 'en');
    equal(first[0].trace.exactUsedKey, 'summary');
    equal(first[0].trace.children[0].usedLng, 'en');
    equal(first[0].trace.children[0].exactUsedKey, 'item_other');

    // missing de-CH candidate before the en hit becomes the hit
    const hit = preview.edit({ lng: 'de-CH', ns: 'catalog', key: 'item_other', value: '{{count}} Artikel' });
    deepEqual(hit.changed, ['basket']);
    equal(hit.snapshot[0].text, 'Basket: 2 Artikel');
    equal(hit.snapshot[0].trace.usedLng, 'en');
    equal(hit.snapshot[0].trace.children[0].usedLng, 'de-CH');
    equal(hit.snapshot[1], first[1]);
    equal(hit.snapshot[2], first[2]);

    // nesting removed: the old child dependency goes with it
    const reword = preview.edit({ lng: 'en', ns: 'catalog', key: 'summary', value: 'Only total: $t(total)' });
    deepEqual(reword.changed, ['basket']);
    matchesPlainT(equal, i18n, appRows, reword.snapshot);
    equal(reword.snapshot[0].text, 'Only total: Total');
    equal(reword.snapshot[0].trace.children.length, 1);
    equal(reword.snapshot[0].trace.children[0].key, 'total');
    equal(reword.snapshot[0].trace.children[0].usedLng, 'en');
    ok(reword.snapshot[0].trace.children[0].text === 'Total');

    const stale = preview.edit({ lng: 'de-CH', ns: 'catalog', key: 'item_other', value: '{{count}} Stück' });
    deepEqual(stale.changed, [], 'removed dependency no longer recomputes');
    matchesPlainT(equal, i18n, appRows, stale.snapshot);
    equal(stale.snapshot[0], reword.snapshot[0]);

    // the body stays identical but the source tree moves: a hit on an existing dependency
    const same = preview.edit({ lng: 'de-CH', ns: 'catalog', key: 'total', value: 'Total' });
    deepEqual(same.changed, ['basket']);
    matchesPlainT(equal, i18n, appRows, same.snapshot);
    equal(same.snapshot[0].text, 'Only total: Total');
    equal(same.snapshot[0].trace.usedLng, 'en');
    equal(same.snapshot[0].trace.children[0].usedLng, 'de-CH');
    equal(same.snapshot[0].trace.children[0].exactUsedKey, 'total');
    equal(i18n.t('summary', { n: 2 }), 'Only total: Total');

    const body = preview.edit({ lng: 'de-CH', ns: 'catalog', key: 'total', value: 'Gesamt' });
    deepEqual(body.changed, ['basket']);
    matchesPlainT(equal, i18n, appRows, body.snapshot);
    equal(body.snapshot[0].text, 'Only total: Gesamt');
    equal(body.snapshot[1], stale.snapshot[1]);
    equal(body.snapshot[2], stale.snapshot[2]);
  });

  await caseOf('isolation', async ({ equal, ok }) => {
    const first = await createAppInstance();
    const second = await createAppInstance();
    const previewA = createPreview(first, appRows);
    const previewB = createPreview(second, appRows);
    const translateA = first.translator.translate;
    const translateB = second.translator.translate;
    const beforeB = previewB.snapshot();
    equal(previewA.snapshot()[0].text, 'Basket: 2 items');
    equal(beforeB[0].text, 'Basket: 2 items');

    const edited = previewA.edit({ lng: 'de-CH', ns: 'catalog', key: 'item_other', value: '{{count}} Artikel' });
    equal(edited.snapshot[0].text, 'Basket: 2 Artikel');
    equal(first.t('summary', { n: 2 }), 'Basket: 2 Artikel');

    // the other editor and its instance see nothing of it
    equal(previewB.snapshot()[0], beforeB[0]);
    equal(second.t('summary', { n: 2 }), 'Basket: 2 items');
    equal(second.t('summary', { n: 2, returnDetails: true }).usedLng, 'en');
    ok(first.translator.translate === translateA);
    ok(second.translator.translate === translateB);
    ok(own(first.translator, 'translate') === false);
    ok(own(second.translator, 'translate') === false);
    ok(own(second.translator, 'resolve') === false);
    ok(own(second.translator, 'getResource') === false);

    // plain calls on both instances still resolve normally, details included
    equal(first.t('summary', { n: 2 }), 'Basket: 2 Artikel');
    equal(second.t('help'), 'Help');
    equal(second.t('summary', { n: 2, returnDetails: true }).usedNS, 'catalog');
  });

  await caseOf('browser_snapshot', async ({ equal, ok }) => {
    class El {
      constructor(tag) {
        this.tagName = tag;
        this.children = [];
        this.dataset = {};
        this.className = '';
        this._text = '';
        this._listeners = {};
      }
      append(...nodes) {
        for (const node of nodes) this.children.push(typeof node === 'string' ? { text: node } : node);
      }
      replaceChildren(...nodes) {
        this.children = [];
        this.append(...nodes);
      }
      addEventListener(type, fn) {
        (this._listeners[type] ||= []).push(fn);
      }
      set textContent(value) {
        this._text = String(value);
        this.children = [];
      }
      get textContent() {
        return this._text + this.children.map((child) => (child.textContent !== undefined ? child.textContent : child.text ?? '')).join('');
      }
    }
    const rootEl = new El('main');
    const formEl = new El('form');
    formEl._fields = { lng: 'de-CH', ns: 'catalog', key: 'item_other', value: '{{count}} Artikel' };
    const document = {
      querySelector(selector) {
        if (selector === '#preview') return rootEl;
        if (selector === 'form') return formEl;
        return null;
      },
      createElement: (tag) => new El(tag),
    };
    class FormData {
      constructor(form) {
        this._entries = Object.entries(form._fields);
      }
      [Symbol.iterator]() {
        return this._entries[Symbol.iterator]();
      }
    }
    const saved = { document: globalThis.document, FormData: globalThis.FormData };
    globalThis.document = document;
    globalThis.FormData = FormData;
    try {
      await import('../app/browser.js?dom-stub');

      const articles = () => rootEl.children.filter((child) => child.tagName === 'article');
      const walk = (node, visit) => {
        visit(node);
        (node.children || []).forEach((child) => child.tagName && walk(child, visit));
      };
      const summaries = (article) => {
        const out = [];
        walk(article, (node) => {
          if (node.tagName === 'summary') out.push(node.textContent);
        });
        return out;
      };

      const initial = articles();
      equal(initial.length, 3);
      equal(initial[0].textContent.includes('Basket: 2 items'), true);
      equal(initial[0].className, '');
      equal(summaries(initial[0]).length, 2, 'source tree is expandable per nested call');
      ok(summaries(initial[0])[0].includes('lng en') && summaries(initial[0])[0].includes('key summary'));
      ok(summaries(initial[0])[1].includes('lng en') && summaries(initial[0])[1].includes('key item_other'));
      ok(summaries(initial[0])[1].includes('count 2'));
      equal(initial[1].textContent.includes('Help'), true);
      equal(initial[2].textContent.includes('Independent'), true);

      formEl._listeners.submit[0]({ preventDefault() {}, target: formEl });
      const updated = articles();
      equal(updated.length, 3);
      equal(updated[0].className, 'changed');
      equal(updated[0].textContent.includes('Basket: 2 Artikel'), true);
      equal(updated[0].textContent.includes('重算'), true);
      ok(summaries(updated[0])[1].includes('lng de-CH') && summaries(updated[0])[1].includes('key item_other'));
      ok(summaries(updated[0])[0].includes('lng en') && summaries(updated[0])[0].includes('key summary'));
      equal(updated[1].className, '');
      equal(updated[2].className, '');
      equal(updated[1].textContent.includes('Help'), true);
      equal(updated[2].textContent.includes('Independent'), true);
    } finally {
      if (saved.document === undefined) delete globalThis.document;
      else globalThis.document = saved.document;
      if (saved.FormData === undefined) delete globalThis.FormData;
      else globalThis.FormData = saved.FormData;
    }
  });
}
