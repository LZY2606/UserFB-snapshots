// Required preview suite, executed by `node task_support/verify.mjs`.
//
// The default export is the runner hook verify.mjs calls with caseOf(name, fn).
// Every case drives the REAL vendored i18next instances (app/session.js for the
// canonical de-CH -> en setup, src/i18next.js for bespoke resource graphs) and
// compares every preview body, after every edit, against a pristine reference
// instance whose t() is never wrapped by a preview.

import { readFile } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';
import { dirname, join } from 'node:path';

import i18next from '../src/i18next.js';
import { createPreview } from '../app/preview.js';
import { createAppInstance, rows as canonicalRows } from '../app/session.js';
import { renderSnapshot, mountEditor } from '../app/browser.js';

const here = dirname(fileURLToPath(import.meta.url));
const repoRoot = join(here, '..');

// A real initialized i18next instance with inline resources. Init options are
// explicit so the resolution behaviour under test is exactly the configured
// one (flat string keys, keySeparator:false, instance-level fallbacks).
async function makeInstance(resources, init = {}) {
  const i18n = i18next.createInstance();
  await i18n.init({
    initAsync: false,
    lng: 'en',
    fallbackLng: 'en',
    ns: ['catalog'],
    defaultNS: 'catalog',
    keySeparator: false,
    resources,
    ...init,
  });
  return i18n;
}

// Build a live (previewed) + pristine (oracle) pair with identical resources.
async function makePair(resources, init = {}) {
  const live = await makeInstance(resources, init);
  const ref = await makeInstance(resources, init);
  return { live, ref };
}

// Apply the same editor change to the previewed instance and to the untouched
// oracle instance, then return the preview edit result.
function editBoth(preview, live, ref, change) {
  const result = preview.edit(change);
  ref.addResource(change.lng, change.ns, change.key, change.value);
  return result;
}

// Every snapshot body must equal the production t() of the pristine instance
// for the same row key/options (the "uncached t()" comparison required by the
// task). Also checks row order/id alignment.
function assertBodiesMatchOracle(c, preview, rowList, ref, label) {
  const snap = preview.snapshot();
  c.equal(snap.length, rowList.length, `${label}: snapshot keeps row count`);
  snap.forEach((row, i) => {
    c.equal(row.id, rowList[i].id, `${label}: row order/id at ${i}`);
    const expected = ref.t(rowList[i].key, rowList[i].options || {});
    c.equal(row.text, expected, `${label}: body of ${row.id} equals uncached t()`);
    c.equal(typeof row.trace, 'object', `${label}: ${row.id} has a trace tree`);
  });
  return snap;
}

const TRACE_FIELDS = ['key', 'count', 'usedLng', 'usedNS', 'exactUsedKey', 'text', 'children'].sort();

function assertTraceShape(c, node, path = 'trace') {
  c.ok(node && typeof node === 'object', `${path}: node is an object`);
  c.deepEqual(Object.keys(node).sort(), TRACE_FIELDS, `${path}: exact node fields`);
  c.ok(Array.isArray(node.children), `${path}: children is an array`);
  c.equal(typeof node.key, 'string', `${path}: key is a string`);
  c.ok(node.count === null || typeof node.count === 'number', `${path}: count is number or null`);
  c.equal(typeof node.text, 'string', `${path}: text is a string`);
  if (node.usedLng === null) {
    c.equal(node.usedNS, null, `${path}: miss has null usedNS`);
    c.equal(node.exactUsedKey, null, `${path}: miss has null exactUsedKey`);
  } else {
    c.ok(typeof node.usedLng === 'string' && typeof node.usedNS === 'string', `${path}: hit sources are strings`);
    c.equal(typeof node.exactUsedKey, 'string', `${path}: exactUsedKey is a string`);
  }
  node.children.forEach((child, i) => assertTraceShape(c, child, `${path}.children[${i}]`));
}

// Minimal DOM so the browser renderer itself can be exercised in Node.
class FakeElement {
  constructor(tag) {
    this.tag = tag;
    this.kids = [];
    this.listeners = {};
    this.className = '';
    this._text = '';
    this.open = false;
  }
  set textContent(v) { this._text = String(v); this.kids = []; }
  get textContent() { return this._text + this.kids.map((k) => k.textContent).join(''); }
  appendChild(child) { this.kids.push(child); return child; }
  append(...children) { children.forEach((child) => this.kids.push(child)); }
  replaceChildren(...children) { this.kids = children; }
  addEventListener(type, fn) { this.listeners[type] = fn; }
}

export default async function run(caseOf) {
  // -----------------------------------------------------------------------
  // 1. Multi-level nesting with different counts, interpolation escaping,
  //    default values, and dependency-precision across rows.
  // -----------------------------------------------------------------------
  await caseOf('nested_counts', async (c) => {
    const resources = {
      'de-CH': { catalog: {} },
      en: {
        catalog: {
          chain: 'Root $t(levelA, {"n": {{n}}})',
          levelA: 'A[$t(levelB, {"n": {{n}}})]',
          levelB: 'B($t(plural, {"count": {{n}}}))',
          plural_one: '{{count}} plural-one',
          plural_other: '{{count}} plural-other',
          mix: 'Mix $t(plural, {"count": 1}) | $t(plural, {"count": 5})',
          esc: 'Hi {{name}}!',
        },
      },
    };
    const init = { lng: 'de-CH', fallbackLng: 'en', ns: ['catalog'], defaultNS: 'catalog', fallbackNS: false };
    const { live, ref } = await makePair(resources, init);
    const rowList = [
      { id: 'deep', key: 'chain', options: { n: 3 } },
      { id: 'mix', key: 'mix', options: {} },
      { id: 'escape', key: 'esc', options: { name: '<a>&"\'' } },
      { id: 'defaulted', key: 'missingMsg', options: { defaultValue: 'Default {{v}}', v: 9 } },
    ];
    const preview = createPreview(live, rowList);
    const s0 = assertBodiesMatchOracle(c, preview, rowList, ref, 'initial');

    // Deep chain: chain -> levelA -> levelB -> plural(count=3 -> other).
    const deep = s0[0].trace;
    c.equal(deep.key, 'chain');
    c.equal(deep.count, null);
    c.equal(deep.usedLng, 'en');
    c.equal(deep.exactUsedKey, 'chain');
    c.equal(deep.text, 'Root A[B(3 plural-other)]');
    c.equal(deep.children.length, 1);
    const levelA = deep.children[0];
    c.equal(levelA.key, 'levelA');
    c.equal(levelA.count, null, 'plain n variable is not a plural count');
    c.equal(levelA.exactUsedKey, 'levelA');
    c.equal(levelA.text, 'A[B(3 plural-other)]');
    const levelB = levelA.children[0];
    c.equal(levelB.key, 'levelB');
    c.equal(levelB.text, 'B(3 plural-other)');
    const plural = levelB.children[0];
    c.equal(plural.key, 'plural');
    c.equal(plural.count, 3);
    c.equal(plural.usedLng, 'en');
    c.equal(plural.usedNS, 'catalog');
    c.equal(plural.exactUsedKey, 'plural_other');
    c.equal(plural.text, '3 plural-other');
    c.deepEqual(plural.children, []);

    // Two nested occurrences of the same key with different counts, in order.
    const mix = s0[1].trace;
    c.equal(mix.text, 'Mix 1 plural-one | 5 plural-other');
    c.equal(mix.children.length, 2);
    c.equal(mix.children[0].count, 1);
    c.equal(mix.children[0].exactUsedKey, 'plural_one');
    c.equal(mix.children[0].text, '1 plural-one');
    c.equal(mix.children[1].count, 5);
    c.equal(mix.children[1].exactUsedKey, 'plural_other');
    c.equal(mix.children[1].text, '5 plural-other');
    c.notEqual(mix.children[0], mix.children[1], 'repeated occurrences are distinct trace nodes');

    // Interpolation escaping is decided by the production interpolator.
    c.equal(s0[2].text, 'Hi &lt;a&gt;&amp;&quot;&#39;!');
    c.equal(s0[2].trace.usedLng, 'en');

    // A missing message with a defaultValue keeps i18next's fallback body and
    // reports null sources.
    c.equal(s0[3].text, 'Default 9');
    c.equal(s0[3].trace.usedLng, null);
    c.equal(s0[3].trace.usedNS, null);
    c.equal(s0[3].trace.exactUsedKey, null);

    s0.forEach((row) => assertTraceShape(c, row.trace, row.id));

    // Editing the _other form invalidates both rows that read it (deep via
    // count=3, mix via count=5), in original row order.
    const r1 = editBoth(preview, live, ref, { lng: 'en', ns: 'catalog', key: 'plural_other', value: '{{count}} PLURAL-OTHER' });
    c.deepEqual(r1.changed, ['deep', 'mix']);
    const s1 = assertBodiesMatchOracle(c, preview, rowList, ref, 'after plural_other edit');
    c.equal(s1[0].text, 'Root A[B(3 PLURAL-OTHER)]');
    c.equal(s1[1].text, 'Mix 1 plural-one | 5 PLURAL-OTHER');
    c.equal(s1[2], s0[2], 'unrecomputed row keeps object identity');
    c.equal(s1[3], s0[3], 'unrecomputed row keeps object identity');
    c.notEqual(s1[0], s0[0], 'recomputed row is a new snapshot object');

    // Editing _one only touches mix (its count=1 occurrence); deep never read
    // plural_one for count=3.
    const r2 = editBoth(preview, live, ref, { lng: 'en', ns: 'catalog', key: 'plural_one', value: '{{count}} PLURAL-ONE' });
    c.deepEqual(r2.changed, ['mix']);
    const s2 = assertBodiesMatchOracle(c, preview, rowList, ref, 'after plural_one edit');
    c.equal(s2[1].text, 'Mix 1 PLURAL-ONE | 5 PLURAL-OTHER');
    c.equal(s2[0], s1[0], 'deep not recomputed: identity preserved');

    // Replacing the escape template itself recomputes only the escape row.
    const r3 = editBoth(preview, live, ref, { lng: 'en', ns: 'catalog', key: 'esc', value: '<b>{{name}}</b>' });
    c.deepEqual(r3.changed, ['escape']);
    const s3 = assertBodiesMatchOracle(c, preview, rowList, ref, 'after esc edit');
    c.equal(s3[2].text, '<b>&lt;a&gt;&amp;&quot;&#39;</b>');
  });

  // -----------------------------------------------------------------------
  // 2. Negative / zero counts drive the real plural branch and the special
  //    _zero candidate lookup; trace records the exact selected key.
  // -----------------------------------------------------------------------
  await caseOf('negative_branch', async (c) => {
    const resources = {
      'de-CH': { catalog: { neg_one: '{{count}} de eins', neg_other: '{{count}} de andere' } },
      en: {
        catalog: {
          neg_one: '{{count}} en one',
          neg_other: '{{count}} en other',
          zeroKey_zero: 'ZERO {{count}}',
          z_other: 'zother {{count}}',
          onlyEn_one: '{{count}} only-en one',
          onlyEn_other: '{{count}} only-en other',
        },
      },
    };
    const init = { lng: 'de-CH', fallbackLng: 'en', ns: ['catalog'], defaultNS: 'catalog', fallbackNS: false };
    const { live, ref } = await makePair(resources, init);
    const rowList = [
      { id: 'negMinusOne', key: 'neg', options: { count: -1 } },
      { id: 'negMinusFive', key: 'neg', options: { count: -5 } },
      { id: 'zeroSpecial', key: 'zeroKey', options: { count: 0 } },
      { id: 'zeroToOther', key: 'z', options: { count: 0 } },
      { id: 'enPluralFallback', key: 'onlyEn', options: { count: 1 } },
    ];
    const preview = createPreview(live, rowList);
    const s0 = assertBodiesMatchOracle(c, preview, rowList, ref, 'negative initial');

    c.equal(s0[0].trace.count, -1);
    c.equal(s0[0].trace.usedLng, 'de-CH');
    c.equal(s0[0].trace.exactUsedKey, 'neg_one');
    c.equal(s0[0].text, '-1 de eins');

    c.equal(s0[1].trace.count, -5);
    c.equal(s0[1].trace.exactUsedKey, 'neg_other');
    c.equal(s0[1].text, '-5 de andere');

    // count=0 tries key_zero before the plural _other candidate.
    c.equal(s0[2].trace.count, 0);
    c.equal(s0[2].trace.usedLng, 'en');
    c.equal(s0[2].trace.exactUsedKey, 'zeroKey_zero');
    c.equal(s0[2].text, 'ZERO 0');

    // No _zero form: the resolver walks to z_other in the fallback language.
    c.equal(s0[3].trace.exactUsedKey, 'z_other');
    c.equal(s0[3].trace.usedLng, 'en');
    c.equal(s0[3].text, 'zother 0');

    // de-CH has no onlyEn forms: the en _one branch wins via language fallback.
    c.equal(s0[4].trace.exactUsedKey, 'onlyEn_one');
    c.equal(s0[4].trace.usedLng, 'en');
    c.equal(s0[4].text, '1 only-en one');

    s0.forEach((row) => assertTraceShape(c, row.trace, row.id));

    const r1 = editBoth(preview, live, ref, { lng: 'de-CH', ns: 'catalog', key: 'neg_one', value: '{{count}} eins neu' });
    c.deepEqual(r1.changed, ['negMinusOne']);
    const s1 = assertBodiesMatchOracle(c, preview, rowList, ref, 'after de neg_one edit');
    c.equal(s1[0].text, '-1 eins neu');
    c.equal(s1[1], s0[1]);
    c.equal(s1[2], s0[2]);

    const r2 = editBoth(preview, live, ref, { lng: 'en', ns: 'catalog', key: 'zeroKey_zero', value: 'NULL-FORM {{count}}' });
    c.deepEqual(r2.changed, ['zeroSpecial']);
    const s2 = assertBodiesMatchOracle(c, preview, rowList, ref, 'after zero edit');
    c.equal(s2[2].text, 'NULL-FORM 0');
  });

  // -----------------------------------------------------------------------
  // 3. Cross-namespace fallback: defaultNS catalog + fallbackNS common,
  //    explicit ns options and ns passed inside nesting options.
  // -----------------------------------------------------------------------
  await caseOf('namespace', async (c) => {
    const live = await createAppInstance();
    const ref = await createAppInstance();
    // A catalog message that reaches into the common namespace via nesting.
    live.addResource('en', 'catalog', 'catalogMsg', 'Catalog: $t(help, {"ns": "common"})');
    ref.addResource('en', 'catalog', 'catalogMsg', 'Catalog: $t(help, {"ns": "common"})');

    const rowList = [
      { id: 'helpDefaultNS', key: 'help', options: {} },
      { id: 'helpExplicitNS', key: 'help', options: { ns: 'common' } },
      { id: 'nestedCrossNS', key: 'catalogMsg', options: {} },
      { id: 'basket', key: 'summary', options: { n: 2 } },
    ];
    const preview = createPreview(live, rowList);
    const s0 = assertBodiesMatchOracle(c, preview, rowList, ref, 'namespace initial');

    c.equal(s0[0].trace.usedNS, 'common');
    c.equal(s0[0].trace.usedLng, 'en');
    c.equal(s0[0].trace.exactUsedKey, 'help');
    c.equal(s0[0].text, 'Help');
    c.equal(s0[1].trace.usedNS, 'common');
    c.equal(s0[2].trace.key, 'catalogMsg');
    c.equal(s0[2].trace.usedNS, 'catalog');
    c.equal(s0[2].trace.children[0].key, 'help');
    c.equal(s0[2].trace.children[0].usedNS, 'common');
    c.equal(s0[2].trace.children[0].exactUsedKey, 'help');
    c.equal(s0[2].trace.children[0].text, 'Help');
    c.equal(s0[2].text, 'Catalog: Help');
    c.equal(s0[3].trace.children[0].usedNS, 'catalog');

    // Editing the common bundle invalidates every row whose parse read it,
    // including the nested cross-namespace child.
    const r1 = editBoth(preview, live, ref, { lng: 'en', ns: 'common', key: 'help', value: 'Help updated' });
    c.deepEqual(r1.changed, ['helpDefaultNS', 'helpExplicitNS', 'nestedCrossNS']);
    const s1 = assertBodiesMatchOracle(c, preview, rowList, ref, 'after common help edit');
    c.equal(s1[0].text, 'Help updated');
    c.equal(s1[1].text, 'Help updated');
    c.equal(s1[2].text, 'Catalog: Help updated');
    c.equal(s1[3], s0[3], 'basket does not depend on common/help');

    // The canonical de-CH -> en plural edit only touches basket.
    const r2 = editBoth(preview, live, ref, { lng: 'de-CH', ns: 'catalog', key: 'item_other', value: '{{count}} Artikel' });
    c.deepEqual(r2.changed, ['basket']);
    const s2 = assertBodiesMatchOracle(c, preview, rowList, ref, 'after de item edit');
    c.equal(s2[3].text, 'Basket: 2 Artikel');
    c.equal(s2[3].trace.children[0].usedLng, 'de-CH');
    c.equal(s2[0], s1[0], 'common rows keep identity when unrelated catalog key changes');

    // A brand-new candidate no parse ever read changes nothing.
    const before = preview.snapshot();
    const r3 = editBoth(preview, live, ref, { lng: 'en', ns: 'catalog', key: 'neverReadKey', value: 'x' });
    c.deepEqual(r3.changed, []);
    const s3 = preview.snapshot();
    s3.forEach((row, i) => c.equal(row, before[i], 'no recompute => every row object identical'));
    assertBodiesMatchOracle(c, preview, rowList, ref, 'after unrelated insert');
  });

  // -----------------------------------------------------------------------
  // 4. Repeated nested messages: each occurrence gets its own trace node,
  //    including the same key repeated with identical parameters.
  // -----------------------------------------------------------------------
  await caseOf('repeated', async (c) => {
    const resources = {
      en: {
        catalog: {
          item_one: '{{count}} one',
          item_other: '{{count}} other',
          rep: 'A=$t(item,{"count":1}) B=$t(item,{"count":2}) C=$t(item,{"count":1})',
          dup: 'D=$t(same) E=$t(same)',
          same: 'same-text',
        },
      },
    };
    const { live, ref } = await makePair(resources, { lng: 'en', fallbackLng: 'en' });
    const rowList = [
      { id: 'rep', key: 'rep', options: {} },
      { id: 'dup', key: 'dup', options: {} },
    ];
    const preview = createPreview(live, rowList);
    const s0 = assertBodiesMatchOracle(c, preview, rowList, ref, 'repeated initial');

    const repChildren = s0[0].trace.children;
    c.equal(repChildren.length, 3);
    c.deepEqual(repChildren.map((n) => [n.key, n.count, n.exactUsedKey]), [
      ['item', 1, 'item_one'],
      ['item', 2, 'item_other'],
      ['item', 1, 'item_one'],
    ]);
    c.deepEqual(repChildren.map((n) => n.text), ['1 one', '2 other', '1 one']);
    c.notEqual(repChildren[0], repChildren[2]);
    c.equal(s0[0].text, 'A=1 one B=2 other C=1 one');

    const dupChildren = s0[1].trace.children;
    c.equal(dupChildren.length, 2);
    c.equal(dupChildren[0].key, 'same');
    c.equal(dupChildren[0].count, null);
    c.equal(dupChildren[0].exactUsedKey, 'same');
    c.equal(dupChildren[0].text, 'same-text');
    c.notEqual(dupChildren[0], dupChildren[1], 'identical repeated nests are separate nodes');
    c.equal(s0[1].text, 'D=same-text E=same-text');

    const r1 = editBoth(preview, live, ref, { lng: 'en', ns: 'catalog', key: 'item_one', value: '{{count}} SOLO' });
    c.deepEqual(r1.changed, ['rep']);
    const s1 = assertBodiesMatchOracle(c, preview, rowList, ref, 'after item_one edit');
    c.deepEqual(s1[0].trace.children.map((n) => n.text), ['1 SOLO', '2 other', '1 SOLO']);
    c.equal(s1[0].trace.children.length, 3, 'tree structure preserved');
    c.equal(s1[1], s0[1], 'dup row untouched');

    const r2 = editBoth(preview, live, ref, { lng: 'en', ns: 'catalog', key: 'same', value: 'SAME!' });
    c.deepEqual(r2.changed, ['dup']);
    const s2 = assertBodiesMatchOracle(c, preview, rowList, ref, 'after same edit');
    c.equal(s2[1].text, 'D=SAME! E=SAME!');
    c.equal(s2[1].trace.children[0].text, 'SAME!');
    c.equal(s2[0], s1[0], 'rep row untouched by same-key edit');

    const r3 = editBoth(preview, live, ref, { lng: 'en', ns: 'catalog', key: 'item_other', value: '{{count}} META' });
    c.deepEqual(r3.changed, ['rep']);
    const s3 = assertBodiesMatchOracle(c, preview, rowList, ref, 'after item_other edit');
    c.equal(s3[0].text, 'A=1 SOLO B=2 META C=1 SOLO');
  });

  // -----------------------------------------------------------------------
  // 5. Edge replacement: a missing candidate becomes a hit with unchanged
  //    rendered text but an updated source tree; old dependencies are removed
  //    when the message stops nesting a key; replacement still invalidates.
  // -----------------------------------------------------------------------
  await caseOf('edge_replacement', async (c) => {
    const live = await createAppInstance();
    const ref = await createAppInstance();
    const rowList = canonicalRows; // basket(summary/n=2), help(common), other(catalog)
    const preview = createPreview(live, rowList);
    const s0 = assertBodiesMatchOracle(c, preview, rowList, ref, 'edge initial');
    c.equal(s0[0].text, 'Basket: 2 items');
    c.equal(s0[0].trace.children[0].usedLng, 'en');
    c.equal(s0[0].trace.children[0].exactUsedKey, 'item_other');

    // Add de-CH item_other with the SAME rendered text as the en fallback:
    // the body does not change, but the source tree must move to de-CH and
    // the row must still be listed as recomputed.
    const r1 = editBoth(preview, live, ref, { lng: 'de-CH', ns: 'catalog', key: 'item_other', value: '{{count}} items' });
    c.deepEqual(r1.changed, ['basket']);
    const s1 = assertBodiesMatchOracle(c, preview, rowList, ref, 'same-text source move');
    c.equal(s1[0].text, 'Basket: 2 items', 'body unchanged');
    c.equal(s1[0].trace.children[0].usedLng, 'de-CH');
    c.equal(s1[0].trace.children[0].usedNS, 'catalog');
    c.equal(s1[0].trace.children[0].exactUsedKey, 'item_other');
    c.equal(s1[1], s0[1], 'help identity stable');
    c.equal(s1[2], s0[2], 'other identity stable');

    // Real value change through the same candidate.
    const r2 = editBoth(preview, live, ref, { lng: 'de-CH', ns: 'catalog', key: 'item_other', value: '{{count}} Artikel' });
    c.deepEqual(r2.changed, ['basket']);
    const s2 = assertBodiesMatchOracle(c, preview, rowList, ref, 'Artikel edit');
    c.equal(s2[0].text, 'Basket: 2 Artikel');

    // Rewrite summary so it only nests total: the item dependency is gone.
    const r3 = editBoth(preview, live, ref, {
      lng: 'en', ns: 'catalog', key: 'summary',
      value: 'Total: $t(total, {"count": {{n}}})',
    });
    c.deepEqual(r3.changed, ['basket']);
    const s3 = assertBodiesMatchOracle(c, preview, rowList, ref, 'summary re-nested');
    c.equal(s3[0].text, 'Total: Total');
    c.equal(s3[0].trace.children.length, 1);
    c.equal(s3[0].trace.children[0].key, 'total');
    c.equal(s3[0].trace.children[0].count, 2);
    c.equal(s3[0].trace.children[0].exactUsedKey, 'total');

    // Editing item_other must no longer recompute basket (old dependency
    // removed from the latest parse), and the snapshot object stays identical.
    const r4 = editBoth(preview, live, ref, { lng: 'de-CH', ns: 'catalog', key: 'item_other', value: '{{count}} neu' });
    c.deepEqual(r4.changed, []);
    const s4 = preview.snapshot();
    c.equal(s4[0], s3[0], 'basket object preserved when no dependency matches');
    assertBodiesMatchOracle(c, preview, rowList, ref, 'stale item edit after dep removal');
    c.equal(s4[0].text, 'Total: Total');

    // Editing the newly depended-on total recomputes basket.
    const r5 = editBoth(preview, live, ref, { lng: 'en', ns: 'catalog', key: 'total', value: 'Totaled {{count}}' });
    c.deepEqual(r5.changed, ['basket']);
    const s5 = assertBodiesMatchOracle(c, preview, rowList, ref, 'total edit');
    c.equal(s5[0].text, 'Total: Totaled 2');
    c.equal(s5[0].trace.children[0].text, 'Totaled 2');

    // The untouched rows never moved through any of these edits.
    c.equal(s5[1].text, 'Help');
    c.equal(s5[2].text, 'Independent');

    // Explicit execution proof via a top-level t() counter: an edit no row
    // depends on performs zero row translations; a matching edit performs
    // exactly one (only the dependent row).
    let topLevelCalls = 0;
    const originalT = live.t;
    live.t = (...args) => {
      topLevelCalls += 1;
      return originalT(...args);
    };
    const spyUnrelated = editBoth(preview, live, ref, { lng: 'en', ns: 'catalog', key: 'zzNoDeps', value: 'nope' });
    c.deepEqual(spyUnrelated.changed, []);
    c.equal(topLevelCalls, 0, 'unrelated edit must not re-execute any row translation');
    const spyTotal = editBoth(preview, live, ref, { lng: 'en', ns: 'catalog', key: 'total', value: 'Totaled again {{count}}' });
    c.deepEqual(spyTotal.changed, ['basket']);
    c.equal(topLevelCalls, 1, 'only the dependent row is translated once');
    const s6 = assertBodiesMatchOracle(c, preview, rowList, ref, 'spy-counted total edit');
    c.equal(s6[0].text, 'Total: Totaled again 2');
  });

  // -----------------------------------------------------------------------
  // 6. Isolation: separate instances/editors do not see each other's state or
  //    resources; two previews on one instance chain without interference;
  //    ordinary t()/returnDetails keep working and no observation state leaks.
  // -----------------------------------------------------------------------
  await caseOf('isolation', async (c) => {
    // Two independent application instances, each with its own preview.
    const a = await createAppInstance();
    const b = await createAppInstance();
    const pa = createPreview(a, canonicalRows);
    const pb = createPreview(b, canonicalRows);

    const ra = pa.edit({ lng: 'de-CH', ns: 'catalog', key: 'item_other', value: '{{count}} Artikel' });
    c.deepEqual(ra.changed, ['basket']);
    c.equal(pa.snapshot()[0].text, 'Basket: 2 Artikel');
    c.equal(pb.snapshot()[0].text, 'Basket: 2 items', 'other instance preview unaffected');
    c.equal(a.t('summary', { n: 2 }), 'Basket: 2 Artikel');
    c.equal(b.t('summary', { n: 2 }), 'Basket: 2 items', 'other instance store untouched');

    const rb = pb.edit({ lng: 'en', ns: 'catalog', key: 'other', value: 'B other' });
    c.deepEqual(rb.changed, ['other']);
    c.equal(pb.snapshot()[2].text, 'B other');
    c.equal(pa.snapshot()[2].text, 'Independent', 'first preview cache unaffected');
    c.equal(a.t('other'), 'Independent', 'first instance store untouched by second edit');
    c.equal(b.t('other'), 'B other');

    // Two previews coexisting on the SAME instance with disjoint row sets:
    // observer wrappers chain and each preview tracks its own dependencies.
    const shared = await createAppInstance();
    const p1 = createPreview(shared, [canonicalRows[0]]);
    const p2 = createPreview(shared, [canonicalRows[1], canonicalRows[2]]);
    const p2Initial = p2.snapshot();

    const r1 = p1.edit({ lng: 'de-CH', ns: 'catalog', key: 'item_other', value: '{{count}} Artikel' });
    c.deepEqual(r1.changed, ['basket']);
    c.equal(p1.snapshot()[0].text, 'Basket: 2 Artikel');
    c.equal(p2.snapshot()[0].text, 'Help');
    c.equal(p2.snapshot()[1].text, 'Independent');
    c.equal(p2.snapshot()[0], p2Initial[0], 'p2 row identity stable after p1 edit');

    const r2 = p2.edit({ lng: 'en', ns: 'catalog', key: 'other', value: 'Changed Other' });
    c.deepEqual(r2.changed, ['other']);
    c.equal(p2.snapshot()[1].text, 'Changed Other');
    c.equal(p1.snapshot()[0], r1.snapshot[0], 'p1 basket object stable after p2 edit');
    c.equal(p1.snapshot()[0].text, 'Basket: 2 Artikel');

    const r3 = p2.edit({ lng: 'en', ns: 'common', key: 'help', value: 'Changed Help' });
    c.deepEqual(r3.changed, ['help']);
    c.equal(p2.snapshot()[0].text, 'Changed Help');

    // The wrapped production entry points still behave exactly as before.
    c.equal(shared.t('summary', { n: 2 }), 'Basket: 2 Artikel');
    c.equal(shared.t('help'), 'Changed Help');
    c.equal(shared.t('other'), 'Changed Other');
    const details = shared.t('summary', { n: 2, returnDetails: true, nest: false });
    c.equal(details.usedLng, 'en');
    c.equal(details.usedNS, 'catalog');
    c.equal(details.exactUsedKey, 'summary');
    c.equal(typeof details.res, 'string');
    const itemDetails = shared.t('item', { count: 1, returnDetails: true, nest: false });
    c.equal(itemDetails.usedLng, 'de-CH', 'plural lateral fallback still observed by normal returnDetails');
    c.equal(itemDetails.exactUsedKey, 'item_other');
    c.equal(itemDetails.res, '1 Artikel');

    // A brand-new instance without any preview is still the pristine app.
    const fresh = await createAppInstance();
    c.equal(fresh.t('summary', { n: 2 }), 'Basket: 2 items');
    c.equal(fresh.t('help'), 'Help');
    c.equal(fresh.t('other'), 'Independent');
  });

  // -----------------------------------------------------------------------
  // 7. Browser integration contract: the served page wires the four form
  //    fields to createPreview/edit and renders text + expandable trace tree
  //    + changed markers in one update; the renderer itself runs under a
  //    minimal DOM and the exact page data flow is exercised.
  // -----------------------------------------------------------------------
  await caseOf('browser_snapshot', async (c) => {
    const html = await readFile(join(repoRoot, 'index.html'), 'utf8');
    const browserSource = await readFile(join(repoRoot, 'app', 'browser.js'), 'utf8');
    const previewSource = await readFile(join(repoRoot, 'app', 'preview.js'), 'utf8');

    for (const field of ['lng', 'ns', 'key', 'value']) {
      c.ok(new RegExp(`name="${field}"`).test(html), `index.html has ${field} input`);
    }
    c.ok(html.includes('app/browser.js'), 'page loads app/browser.js');
    c.ok(previewSource.includes('export function createPreview'), 'preview module exports createPreview');
    c.ok(browserSource.includes('createPreview(i18n'), 'browser constructs the preview');
    c.ok(browserSource.includes('preview.edit('), 'browser calls preview.edit with form values');
    c.ok(browserSource.includes('renderSnapshot('), 'browser has a single snapshot render pass');
    c.ok(browserSource.includes('changed'), 'browser renders recomputed-row markers');
    c.ok(browserSource.includes('trace'), 'browser renders the source tree');
    c.ok(browserSource.includes('<details') || browserSource.includes("createElement('details')"), 'tree uses expandable details');

    // The browser module loads in Node (its DOM auto-bootstrap is guarded).
    c.equal(typeof renderSnapshot, 'function');
    c.equal(typeof mountEditor, 'function');

    // Exercise the real renderer + submit path with a tiny DOM.
    const fakeDocument = { createElement: (tag) => new FakeElement(tag) };
    const originalDocument = globalThis.document;
    const originalFormData = globalThis.FormData;
    globalThis.document = fakeDocument;
    globalThis.FormData = class {
      constructor(form) { this.entries = Object.entries(form.data); }
      [Symbol.iterator]() { return this.entries[Symbol.iterator](); }
    };
    try {
      const i18n = await createAppInstance();
      const container = new FakeElement('main');
      const status = new FakeElement('div');
      const form = new FakeElement('form');
      form.data = { lng: 'de-CH', ns: 'catalog', key: 'item_other', value: '{{count}} Artikel' };
      const mounted = mountEditor(i18n, canonicalRows, form, container, status);
      c.equal(container.kids.length, 3, 'initial render has one card per row');
      c.ok(/已载入 3 行/.test(status.textContent), 'initial status text');

      form.listeners.submit({ preventDefault() {} });
      c.ok(/本次重算 1 行：basket/.test(status.textContent), 'submit status lists basket');
      const basketCard = container.kids[0];
      c.ok(basketCard.className.includes('is-changed'), 'changed card gets marker class');
      c.equal(basketCard.kids.find((k) => k.className === 'row-text').textContent, 'Basket: 2 Artikel');
      c.ok(basketCard.textContent.includes('de-CH / catalog · item_other'), 'tree shows new source');
      c.equal(typeof mounted.snapshot, 'function');
    } finally {
      if (originalDocument === undefined) delete globalThis.document;
      else globalThis.document = originalDocument;
      if (originalFormData === undefined) delete globalThis.FormData;
      else globalThis.FormData = originalFormData;
    }

    // The exact data flow the page performs, asserted on the canonical app.
    const pageI18n = await createAppInstance();
    const pagePreview = createPreview(pageI18n, canonicalRows);
    const initial = pagePreview.snapshot();
    c.deepEqual(initial.map((row) => row.id), ['basket', 'help', 'other']);
    c.equal(initial[0].text, 'Basket: 2 items');
    const result = pagePreview.edit({ lng: 'de-CH', ns: 'catalog', key: 'item_other', value: '{{count}} Artikel' });
    c.deepEqual(result.changed, ['basket']);
    c.deepEqual(Object.keys(result.snapshot[0].trace).sort(), TRACE_FIELDS);
    c.equal(result.snapshot[0].text, 'Basket: 2 Artikel');
    c.equal(result.snapshot[0].trace.children[0].usedLng, 'de-CH');
  });
}
