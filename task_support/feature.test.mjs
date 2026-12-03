// Feature tests for tRich(keys, options): whole-candidate rich resolution with reference
// closures, per-language fallback, plural/context suffix ordering, local ref overrides and
// commit-phase slot semantics.
//
// Runner contract (see task_support/run-target.mjs): export `cases` with one case per group
// name closure | plural | slots; each run(check) asserts through the supplied check methods.
import i18nextDefault, { RichResolutionError } from '../src/index.js';

const createI18n = async (resources, extra = {}) => {
  const i18n = i18nextDefault.createInstance();
  await i18n.init({
    lng: 'ru',
    fallbackLng: 'en',
    initAsync: false,
    resources,
    ...extra,
  });
  return i18n;
};

// The task's headline scenario: ru/notice_few exists and is rich but its common:action
// dependency is missing in ru; en/notice_other and its closure are complete.
const headlineResources = {
  ru: {
    translation: {
      item_few: '{{count}} товара',
      notice_few: {
        $rich: [
          { text: 'У вас ' },
          { var: 'count' },
          { text: ' уведомления. ' },
          { ref: 'common:action' },
          { text: ' ' },
          { slot: 'link', children: [{ text: 'перейти' }] },
        ],
      },
    },
  },
  en: {
    translation: {
      item_other: '{{count}} items',
      notice_other: {
        $rich: [
          { text: 'You have ' },
          { var: 'count' },
          { text: ' notifications. ' },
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
};

const linkSlotFactory = (calls, returnValue) => (children, meta) => {
  const ret = returnValue || { id: `link-${calls.length}`, children };
  calls.push({ children, meta, ret });
  return ret;
};

// ---------------------------------------------------------------------------
// group: closure — candidate order, whole-closure validation and fallback
// ---------------------------------------------------------------------------
const runClosure = async (check) => {
  // --- entry points are wired to the instance, the default export and fixed.rich ---
  check.equal(typeof i18nextDefault.tRich, 'function', 'default export exposes tRich');
  check.equal(typeof i18nextDefault.getFixedT('en').rich, 'function', 'getFixedT result has rich');
  check.ok(i18nextDefault.RichResolutionError === RichResolutionError, 'error class is exposed on the default instance');

  const wired = await createI18n({
    ru: {
      translation: {
        item_few: '{{count}} товара',
        notice_few: { $rich: [{ text: 'RU notice' }, { slot: 'link', children: [{ text: 'ru' }] }] },
      },
      common: { action: { $rich: [{ text: 'Действие' }] } },
    },
    en: {
      translation: {
        item_other: '{{count}} items',
        notice_other: { $rich: [{ text: 'EN notice' }, { slot: 'link', children: [{ text: 'en' }] }] },
      },
      common: { action: { $rich: [{ text: 'Action' }] } },
    },
  });
  check.equal(typeof wired.tRich, 'function', 'instance exposes tRich');

  // plain t() behavior is untouched and still uses interpolation/plurals
  check.equal(wired.t('item', { count: 3 }), '3 товара', 'plain t ru few still works');
  const fixedRu = wired.getFixedT('ru');
  check.equal(fixedRu('item', { count: 3 }), '3 товара', 'fixed t ru keeps binding');
  const fixedEn = wired.getFixedT('en');
  check.equal(fixedEn('item', { count: 3 }), '3 items', 'fixed t en keeps binding');

  // fixed.rich follows the same language/namespace defaults as the fixed plain call
  const fixedRichCalls = [];
  const fixedRuRich = fixedRu.rich('notice', {
    count: 3,
    values: {},
    slots: { link: linkSlotFactory(fixedRichCalls) },
  });
  check.equal(fixedRuRich.usedLng, 'ru', 'fixed.rich inherits fixed lng ru');
  check.equal(fixedRuRich.exactUsedKey, 'notice_few', 'fixed.rich uses ru plural form');
  const fixedEnRich = fixedEn.rich('notice', {
    count: 3,
    values: {},
    slots: { link: linkSlotFactory(fixedRichCalls) },
  });
  check.equal(fixedEnRich.usedLng, 'en', 'fixed.rich inherits fixed lng en');
  check.equal(fixedEnRich.exactUsedKey, 'notice_other', 'fixed.rich uses en plural form');
  check.deepEqual(fixedRichCalls.map((c) => c.meta.lng), ['ru', 'en'], 'slot meta follows each fixed binding');

  // cloneInstance gets its own language setting while sharing the live store
  const clone = wired.cloneInstance({ lng: 'en' });
  check.equal(wired.language, 'ru', 'parent instance language unchanged by clone');
  check.equal(clone.language, 'en', 'clone adopts its own lng option');
  check.equal(clone.t('item', { count: 3 }), '3 items', 'clone plain t uses en');
  const cloneRich = clone.tRich('notice', {
    count: 3,
    values: {},
    slots: { link: linkSlotFactory([]) },
  });
  check.equal(cloneRich.usedLng, 'en', 'clone.tRich uses clone language en');
  const cloneFixedRu = clone.getFixedT('ru');
  const cloneFixedRuRich = cloneFixedRu.rich('notice', {
    count: 3,
    values: {},
    slots: { link: linkSlotFactory([]) },
  });
  check.equal(cloneFixedRuRich.usedLng, 'ru', 'clone fixed.rich explicit ru overrides clone language');
  const cloneUnfixedRich = clone.getFixedT().rich('notice', {
    count: 3,
    values: {},
    slots: { link: linkSlotFactory([]) },
  });
  check.equal(cloneUnfixedRich.usedLng, 'en', 'clone getFixedT().rich falls back to clone language');

  // --- headline: missing sub-reference in ru invalidates the whole ru candidate ---
  const headline = await createI18n(headlineResources);
  const headlineCalls = [];
  const headlineResult = headline.tRich('notice', {
    count: 3,
    values: { count: 3 },
    slots: { link: linkSlotFactory(headlineCalls) },
  });
  check.equal(headlineResult.usedLng, 'en', 'whole notice falls back to en language');
  check.equal(headlineResult.usedNS, 'translation', 'hit namespace reported');
  check.equal(headlineResult.exactUsedKey, 'notice_other', 'en count 3 resolves notice_other');
  check.deepEqual(headlineResult.parts, [
    'You have 3 notifications. View details ',
    headlineCalls[0].ret,
  ], 'merged text + opaque slot object make up parts');
  check.ok(headlineResult.parts[1] === headlineCalls[0].ret, 'slot object identity is preserved in parts');
  // The failed ru candidate's slot was never committed: exactly one slot call, with en meta.
  check.equal(headlineCalls.length, 1, 'failed ru candidate executes zero slots; en slot runs once');
  check.deepEqual(headlineCalls[0].meta, { lng: 'en', ns: 'translation', key: 'notice_other' });
  check.deepEqual(headlineCalls[0].children, ['Open'], 'slot receives normalized rendered children');

  // --- all candidates exhausted: RichResolutionError with ordered attempts, no key returned ---
  let missingError;
  check.throws(
    () => headline.tRich('ghost.key', { slots: {} }),
    (err) => {
      missingError = err;
      return err.name === 'RichResolutionError';
    },
  );
  check.ok(missingError instanceof RichResolutionError, 'throws RichResolutionError class');
  check.deepEqual(missingError.attempts, [
    { lng: 'ru', ns: 'translation', key: 'ghost.key', reason: 'not_found' },
    { lng: 'en', ns: 'translation', key: 'ghost.key', reason: 'not_found' },
  ], 'attempts record every tried candidate in resolve order');
  check.ok(missingError.attempts.every((a) => typeof a.reason === 'string' && a.reason.length > 0), 'each attempt carries a reason');
  check.ok(!missingError.message.startsWith('ghost.key'), 'the key is not silently returned as the result');

  // --- cycle in the ru closure invalidates ru and falls back to a complete en candidate ---
  const cycleFallback = await createI18n({
    ru: {
      translation: { cycleRoot: { $rich: [{ ref: 'cyc:a' }] } },
      cyc: {
        a: { $rich: [{ ref: 'cyc:b' }] },
        b: { $rich: [{ ref: 'cyc:a' }] },
      },
    },
    en: {
      translation: { cycleRoot: { $rich: [{ text: 'en cycle root complete' }] } },
    },
  });
  const cycleResult = cycleFallback.tRich('cycleRoot', { slots: {} });
  check.equal(cycleResult.usedLng, 'en', 'cyclic ru closure falls back to en');
  check.deepEqual(cycleResult.parts, ['en cycle root complete']);

  const cycleOnly = await createI18n({
    ru: {
      translation: { cycleRoot: { $rich: [{ ref: 'cyc:a' }] } },
      cyc: {
        a: { $rich: [{ ref: 'cyc:b' }] },
        b: { $rich: [{ ref: 'cyc:a' }] },
      },
    },
  });
  let cycleError;
  check.throws(
    () => cycleOnly.tRich('cycleRoot', { slots: {} }),
    (err) => {
      cycleError = err;
      return err.name === 'RichResolutionError';
    },
  );
  check.ok(cycleError.attempts.some((a) => a.lng === 'ru' && a.key === 'cycleRoot' && a.reason === 'cycle'),
    'cycle attempt carries reason cycle');

  // --- the same shared sub-message referenced by two siblings is legal, not a cycle ---
  const shared = await createI18n({
    ru: {
      translation: {
        dupRoot: { $rich: [{ ref: 'common:action' }, { text: '+' }, { ref: 'common:action' }] },
      },
      common: { action: { $rich: [{ text: 'A' }] } },
    },
  });
  const dupResult = shared.tRich('dupRoot', { slots: {} });
  check.equal(dupResult.usedLng, 'ru', 'shared sibling references resolve in ru');
  check.deepEqual(dupResult.parts, ['A+A'], 'duplicate references both expand and text merges');

  // key arrays follow the same priority order as t(): earlier keys are fully walked before later ones
  const arrayCalls = [];
  const arrayResult = headline.tRich(['noSuchKey', 'notice'], {
    count: 3,
    values: { count: 3 },
    slots: { link: linkSlotFactory(arrayCalls) },
  });
  check.equal(arrayResult.usedLng, 'en', 'array key search reaches notice and its en candidate');
  check.equal(arrayResult.exactUsedKey, 'notice_other');
  check.equal(arrayCalls.length, 1, 'only the winning en notice commits its slot');

  // --- no failure memory: adding the missing resource lets the next call select ru again ---
  const reseedCalls = [];
  headline.addResource('ru', 'common', 'action', { $rich: [{ text: 'Russian action' }] });
  const reseeded = headline.tRich('notice', {
    count: 3,
    values: { count: 3 },
    slots: { link: linkSlotFactory(reseedCalls) },
  });
  check.equal(reseeded.usedLng, 'ru', 'after resources are added ru is selected again');
  check.equal(reseeded.exactUsedKey, 'notice_few', 'ru plural key re-resolved with ru morphology');
  check.equal(reseeded.parts[0], 'У вас 3 уведомления. Russian action ', 'new ru dependency is used');
  check.ok(reseeded.parts[1] === reseedCalls[0].ret, 'reseeded slot object identity preserved');
  check.deepEqual(reseedCalls[0].meta, { lng: 'ru', ns: 'translation', key: 'notice_few' });

  // --- text nodes are verbatim: no HTML, interpolation or $t processing ---
  const literal = await createI18n({
    ru: { translation: { lit: { $rich: [
      { text: '{{count}} and $t(item) and <b>html</b>' },
      { var: 'z' },
    ] } } },
  });
  const literalResult = literal.tRich('lit', { values: { z: 42 }, slots: {} });
  check.deepEqual(literalResult.parts, ['{{count}} and $t(item) and <b>html</b>42'], 'text and var bypass interpolation/HTML');

  // --- variable type rules: non-string/number/boolean or missing makes the candidate unusable ---
  const vars = await createI18n({
    ru: { translation: { badVar: { $rich: [{ var: 'nope' }] } } },
    en: { translation: { badVar: { $rich: [{ var: 'obj' }] } } },
  });
  let varError;
  check.throws(
    () => vars.tRich('badVar', { values: { obj: { x: 1 } }, slots: {} }),
    (err) => { varError = err; return err.name === 'RichResolutionError'; },
  );
  check.ok(varError.attempts.every((a) => a.reason === 'var_unavailable'), 'both candidates fail on var');
  const goodVars = await createI18n({
    ru: { translation: { okVar: { $rich: [{ var: 'n' }, { text: '/' }, { var: 'flag' }, { text: '/' }, { var: 's' }] } } },
  });
  const okVarResult = goodVars.tRich('okVar', { values: { n: 7, flag: true, s: 'x' }, slots: {} });
  check.deepEqual(okVarResult.parts, ['7/true/x'], 'number/boolean/string vars stringify and merge');

  // --- non-rich root and illegal nodes invalidate the candidate ---
  const badShapes = await createI18n({
    ru: { translation: {
      plainRoot: 'just a string',
      illegalRoot: { $rich: [{ unknown: 1 }] },
      badTextRoot: { $rich: [{ text: 123 }] },
      noChildrenRoot: { $rich: [{ slot: 's', children: 'nope' }] },
    } },
  });
  let shapeError;
  check.throws(() => badShapes.tRich('plainRoot', { slots: {} }), (err) => { shapeError = err; return true; });
  check.equal(shapeError.attempts[0].reason, 'not_rich', 'plain string root is not a rich resource');
  for (const [key, reason] of [
    ['illegalRoot', 'invalid_node'],
    ['badTextRoot', 'invalid_node'],
    ['noChildrenRoot', 'invalid_node'],
  ]) {
    let e;
    check.throws(() => badShapes.tRich(key, { slots: { s: () => ({}) } }), (err) => { e = err; return err.name === 'RichResolutionError'; });
    check.equal(e.attempts[0].reason, reason, `${key} reports ${reason}`);
  }
};

// ---------------------------------------------------------------------------
// group: plural — morphology per language, context, local ref option isolation
// ---------------------------------------------------------------------------
const runPlural = async (check) => {
  // ru count 3 uses _few; a broken ru closure falls through to en where count 3 is _other.
  const pluralFallback = await createI18n({
    ru: {
      translation: { pluralNotice_few: { $rich: [{ ref: 'pcommon:dep' }] } },
    },
    en: {
      translation: { pluralNotice_other: { $rich: [{ text: 'EN plural other' }] } },
      pcommon: { dep: { $rich: [{ text: 'dep' }] } },
    },
  });
  const pf = pluralFallback.tRich('pluralNotice', { count: 3, slots: {} });
  check.equal(pf.usedLng, 'en', 'plural fallback recomputes morphology for en');
  check.equal(pf.exactUsedKey, 'pluralNotice_other', 'en count 3 suffix is _other, not ru _few');
  check.deepEqual(pf.parts, ['EN plural other']);

  // context + plural are rebuilt per fallback language: ru compact_one is broken, en compact_other wins.
  const contextFallback = await createI18n({
    ru: {
      translation: { ctxNotice_compact_one: { $rich: [{ ref: 'x:missing' }] } },
    },
    en: {
      translation: { ctxNotice_compact_other: { $rich: [{ text: 'EN compact other' }] } },
    },
  });
  const cf = contextFallback.tRich('ctxNotice', { context: 'compact', count: 1, slots: {} });
  check.equal(cf.usedLng, 'en', 'context fallback lands in en');
  check.equal(cf.exactUsedKey, 'ctxNotice_compact_other', 'context+plural suffix order in en');
  check.deepEqual(cf.parts, ['EN compact other']);

  // context-only selection inside the hit language still uses the existing context suffix order
  const contextOnly = await createI18n({
    ru: { translation: {
      greet: { $rich: [{ text: 'ru plain' }] },
      greet_compact: { $rich: [{ text: 'ru compact' }] },
    } },
  });
  check.equal(contextOnly.tRich('greet', { context: 'compact', slots: {} }).exactUsedKey, 'greet_compact');
  check.deepEqual(contextOnly.tRich('greet', { context: 'compact', slots: {} }).parts, ['ru compact']);
  check.equal(contextOnly.tRich('greet', { slots: {} }).exactUsedKey, 'greet');

  // zero count uses the _zero lookup first through the shared suffix path
  const zero = await createI18n({
    ru: { translation: { zeroNotice_zero: { $rich: [{ text: 'zero form' }] }, zeroNotice_few: { $rich: [{ text: 'few form' }] } } },
  });
  const zr = zero.tRich('zeroNotice', { count: 0, slots: {} });
  check.equal(zr.exactUsedKey, 'zeroNotice_zero', 'count 0 prefers the _zero key');
  check.deepEqual(zr.parts, ['zero form']);

  // ref.options count overrides apply only to that subtree; siblings and the caller stay isolated
  const isolationOptions = { ns: 'iso', count: 3, context: 'rootctx', values: {}, slots: {} };
  const isolationSnapshot = JSON.parse(JSON.stringify(isolationOptions));
  const isolation = await createI18n({
    ru: {
      iso: {
        root: { $rich: [
          { ref: 'iso:a', options: { count: 1 } },
          { text: '/' },
          { ref: 'iso:b', options: { count: 5 } },
          { text: '/' },
          { ref: 'iso:c' },
        ] },
        a_one: { $rich: [{ text: 'A-one' }] },
        b_other: { $rich: [{ text: 'B-other' }] },
        c_rootctx_other: { $rich: [{ text: 'C-rootctx' }] },
        c_other: { $rich: [{ text: 'C-other' }] },
      },
    },
  });
  const rootResource = isolation.getResource('ru', 'iso', 'root');
  const aOptions = rootResource.$rich[0].options;
  const aSnapshot = JSON.parse(JSON.stringify(aOptions));
  const isoResult = isolation.tRich('root', isolationOptions);
  check.deepEqual(isoResult.parts, ['A-one/B-other/C-rootctx'], 'local counts resolve sibling subtrees; inherited root context applies to c');
  check.equal(isolationOptions.count, 3, 'caller options count untouched');
  check.equal(isolationOptions.context, 'rootctx', 'caller options context untouched');
  check.deepEqual(isolationOptions, isolationSnapshot, 'caller options object not mutated');
  check.deepEqual(aOptions, aSnapshot, 'ref options object not mutated');
  check.equal(rootResource.$rich[4].options, undefined, 'sibling without options inherits rather than sharing overrides');
  check.equal(rootResource.$rich[2].options.count, 5, 'the second ref keeps its own count override');

  // context + count overrides are subtree-local
  const override = await createI18n({
    ru: {
      ov: {
        root: { $rich: [
          { ref: 'ov:child', options: { context: 'compact', count: 1 } },
          { text: '/' },
          { ref: 'ov:plain' },
        ] },
        child_compact_one: { $rich: [{ text: 'compact-one' }] },
        plain_other: { $rich: [{ text: 'plain-other' }] },
      },
    },
  });
  const ovResult = override.tRich('root', { ns: 'ov', count: 2, slots: {} });
  check.deepEqual(ovResult.parts, ['compact-one/plain-other'], 'ref context/count overrides drive subtree suffix selection; siblings keep inherited count');

  // ordinal override uses the ordinal suffix path of the subtree language (en count 1 -> _ordinal_one)
  const ordinal = await createI18n({
    en: {
      ov: {
        root: { $rich: [{ ref: 'ov:ord', options: { ordinal: true, count: 1 } }] },
        ord_ordinal_one: { $rich: [{ text: 'ordinal-one' }] },
      },
    },
  }, { lng: 'en' });
  const ordResult = ordinal.tRich('root', { ns: 'ov', slots: {} });
  check.equal(ordResult.exactUsedKey, 'root', 'root itself has no count and hits the plain key');
  check.deepEqual(ordResult.parts, ['ordinal-one'], 'ref ordinal/count override selects the ordinal form');
};

// ---------------------------------------------------------------------------
// group: slots — commit order, arguments, identity, error semantics
// ---------------------------------------------------------------------------
const runSlots = async (check) => {
  const order = [];
  const calls = [];
  const innerRet = { id: 'inner-obj' };
  const outerRet = { id: 'outer-obj' };
  const linkRet = { id: 'link-obj' };
  const slotInstance = await createI18n({
    ru: { translation: {
      tree: { $rich: [
        { slot: 'outer', children: [
          { text: 'before-' },
          { slot: 'inner', children: [{ text: 'x' }] },
          { text: '-after' },
        ] },
        { slot: 'link', children: [{ text: 'L' }] },
      ] },
      twice: { $rich: [
        { slot: 'link', children: [{ text: 'a' }] },
        { text: '/' },
        { slot: 'link', children: [{ text: 'b' }] },
      ] },
      merge: { $rich: [
        { text: 'He' }, { text: 'llo' }, { text: '' }, { var: 'v' }, { text: '!' },
      ] },
      badReturn: { $rich: [{ slot: 'bad', children: [{ text: 'x' }] }] },
      nullReturn: { $rich: [{ slot: 'nullish', children: [{ text: 'x' }] }] },
      slotBoom: { $rich: [{ slot: 'boom', children: [{ text: 'ru' }] }] },
      childBoom: { $rich: [{ slot: 'parent', children: [{ slot: 'child', children: [{ text: 'c' }] }] }] },
      failCandidate: { $rich: [
        { slot: 'present', children: [{ text: 'a' }] },
        { ref: 'nowhere:missing' },
      ] },
    } },
    en: { translation: {
      slotBoom: { $rich: [{ slot: 'boom', children: [{ text: 'en' }] }] },
      failCandidate: { $rich: [
        { slot: 'present', children: [{ text: 'a' }] },
        { bogus: 1 },
      ] },
    } },
  });

  // --- nested order: children left-to-right, child slots before parent slot ---
  const treeResult = slotInstance.tRich('tree', {
    slots: {
      inner: (children, meta) => { order.push('inner'); calls.push({ name: 'inner', children, meta }); return innerRet; },
      outer: (children, meta) => { order.push('outer'); calls.push({ name: 'outer', children, meta }); return outerRet; },
      link: (children, meta) => { order.push('link'); calls.push({ name: 'link', children, meta }); return linkRet; },
    },
  });
  check.deepEqual(order, ['inner', 'outer', 'link'], 'slot call order is DFS left-to-right, children before parents');
  check.deepEqual(calls[0], { name: 'inner', children: ['x'], meta: { lng: 'ru', ns: 'translation', key: 'tree' } }, 'inner slot args/meta');
  check.deepEqual(calls[1].children, ['before-', innerRet, '-after'], 'parent receives normalized child parts with nested object identity');
  check.ok(calls[1].children[1] === innerRet, 'nested slot object keeps reference identity inside parent children');
  check.deepEqual(calls[1].meta, { lng: 'ru', ns: 'translation', key: 'tree' }, 'parent meta points at containing resource key');
  check.deepEqual(calls[2], { name: 'link', children: ['L'], meta: { lng: 'ru', ns: 'translation', key: 'tree' } }, 'top-level sibling slot args/meta');
  check.deepEqual(treeResult.parts, [outerRet, linkRet], 'top-level parts are the slot return objects only');
  check.ok(treeResult.parts[0] === outerRet && treeResult.parts[1] === linkRet, 'returned objects keep identity in parts');

  // --- same slot name twice is called twice, each return placed by identity ---
  const twiceCalls = [];
  const twiceResult = slotInstance.tRich('twice', {
    slots: {
      link: (children, meta) => {
        const ret = { id: `twice-${twiceCalls.length}`, children, meta };
        twiceCalls.push(ret);
        return ret;
      },
    },
  });
  check.equal(twiceCalls.length, 2, 'same-named slot invoked once per node');
  check.deepEqual(twiceCalls.map((r) => r.children), [['a'], ['b']], 'each call gets its own children');
  check.deepEqual(twiceResult.parts, [twiceCalls[0], '/', twiceCalls[1]], 'two opaque objects separated by merged text');
  check.ok(twiceResult.parts[0] === twiceCalls[0] && twiceResult.parts[2] === twiceCalls[1], 'both identities preserved');

  // --- adjacent text merge and empty text removal, including a var ---
  const mergeResult = slotInstance.tRich('merge', { values: { v: ' world' }, slots: {} });
  check.deepEqual(mergeResult.parts, ['Hello world!'], 'adjacent text/var strings merge; empty text dropped');

  // --- failed candidates perform zero slot calls ---
  let presentCalls = 0;
  let failError;
  check.throws(
    () => slotInstance.tRich('failCandidate', { slots: { present: () => { presentCalls += 1; return {}; } } }),
    (err) => { failError = err; return err.name === 'RichResolutionError'; },
  );
  check.equal(presentCalls, 0, 'no slot function runs while candidates only fail validation');
  check.deepEqual(failError.attempts.map((a) => a.reason), ['ref_missing', 'invalid_node'], 'ru ref failure then en illegal node recorded');

  // --- slot returning a non-object is a clear error ---
  check.throws(
    () => slotInstance.tRich('badReturn', { slots: { bad: () => 'not-an-object' } }),
    /must return an object/,
    'string slot return throws a clear TypeError',
  );
  check.throws(
    () => slotInstance.tRich('nullReturn', { slots: { nullish: () => null } }),
    /must return an object/,
    'null slot return throws',
  );

  // --- a slot throwing propagates the same error and does not retry the next candidate ---
  const boomError = new Error('slot exploded');
  let boomCalls = 0;
  check.throws(
    () => slotInstance.tRich('slotBoom', { slots: { boom: () => { boomCalls += 1; throw boomError; } } }),
    (err) => err === boomError,
    'the slot\'s own exception propagates unchanged',
  );
  check.equal(boomCalls, 1, 'throwing slot is not retried against the en candidate');

  // --- child slot side effects already happened when a parent slot throws; no rollback/retry ---
  let childCalls = 0;
  let parentCalls = 0;
  const parentError = new Error('parent exploded');
  check.throws(
    () => slotInstance.tRich('childBoom', {
      slots: {
        child: () => { childCalls += 1; return { child: true }; },
        parent: () => { parentCalls += 1; throw parentError; },
      },
    }),
    (err) => err === parentError,
  );
  check.equal(childCalls, 1, 'child slot ran before the parent failure');
  check.equal(parentCalls, 1, 'parent slot ran once');

  // --- a slot inside a referenced sub-message is committed at the ref position with the
  // sub-message's own coordinates in meta, and its object identity flows into the root parts ---
  const refSlotCalls = [];
  const refSlotReturn = { id: 'ref-slot' };
  const refSlotInstance = await createI18n({
    ru: {
      translation: { widgetRoot: { $rich: [{ ref: 'common:widget' }] } },
      common: { widget: { $rich: [{ text: 'W-' }, { slot: 'btn', children: [{ text: 'ok' }] }] } },
    },
  });
  const refSlotResult = refSlotInstance.tRich('widgetRoot', {
    slots: { btn: (children, meta) => { refSlotCalls.push({ children, meta }); return refSlotReturn; } },
  });
  check.deepEqual(refSlotResult.usedNS, 'translation', 'root hit namespace stays translation');
  check.deepEqual(refSlotResult.parts, ['W-', refSlotReturn], 'ref content is inlined and its slot object kept');
  check.ok(refSlotResult.parts[1] === refSlotReturn, 'slot object from a sub-message keeps identity');
  check.equal(refSlotCalls.length, 1, 'sub-message slot called once');
  check.deepEqual(refSlotCalls[0].meta, { lng: 'ru', ns: 'common', key: 'widget' }, 'slot meta identifies the containing sub-resource');
  check.deepEqual(refSlotCalls[0].children, ['ok']);
};

export const cases = [
  { name: 'closure', run: runClosure },
  { name: 'plural', run: runPlural },
  { name: 'slots', run: runSlots },
];

export default cases;
