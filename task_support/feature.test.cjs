'use strict';

/**
 * Tests for tParts(): a structured tree of text and caller-registered slot nodes.
 * Run with: node --test task_support/feature.test.cjs
 */

const test = require('node:test');
const assert = require('node:assert/strict');
const i18next = require('../src/index.js').default;

const Component = (props) => ({ type: 'Component', props });
const Link = (props) => ({ type: 'Link', props });
const Em = (props) => ({ type: 'Em', props });
const Strong = (props) => ({ type: 'Strong', props });
const Topic = (props) => ({ type: 'Topic', props });
const Badge = (props) => ({ type: 'Badge', props });

function make(resources, options = {}) {
  const instance = i18next.createInstance();
  instance.init({ lng: 'en', resources, ...options });
  return instance;
}

const text = (value) => ({ node: 'text', value });
const slot = (name, component, children = []) => ({ node: 'slot', slot: name, component, children });

const messages = {
  en: {
    translation: {
      welcome: '欢迎 <name>{{user}}</name>，$t(common:terms)',
      forgeTag: 'Hi {{value}}',
      forgeNest: 'Nest {{value}}',
      outer: 'Outer <em>$t(inner)</em> tail',
      inner: 'inner <strong>{{value}}</strong>',
      sneakyInner: 'inner <x>nested</x>',
      plural_one: 'One <strong>{{count}}</strong> item',
      plural_other: '{{count}} <strong>items</strong> and <more>more</more>',
      readMore: 'Read <link>more</link> about <topic>{{topic}}</topic>',
      repeated: '<link>one</link> and <link>two</link>',
      unclosed: 'a <em>open',
      strayClose: 'a </em> b',
      attrTag: 'a <em class="x">b</em>',
      nestedUnclosed: 'outer <em>$t(innerUnclosed)</em>',
      innerUnclosed: 'inner <strong>open',
      badValue: 'Value {{value}}',
      formatted: 'Formatted {{value, upper}}',
      formattedNest: 'Formatted {{value, makeNest}}',
      missing: 'missing key',
    },
    common: {
      terms: '条款',
      nested: '<badge>new</badge> $t(translation:inner)',
    },
  },
  de: {
    translation: {
      welcome: 'Hallo <name>{{user}}</name>',
    },
    common: { terms: 'Bedingungen' },
  },
};

test('builds text and slot nodes for a message with interpolation and nesting', () => {
  const i = make(messages);
  const parts = i.tParts('welcome', {
    user: 'Ada',
    slots: { name: Component },
  });

  assert.deepEqual(parts, [
    text('欢迎 '),
    slot('name', Component, [text('Ada')]),
    text('，条款'),
  ]);

  // structural metadata, without polluting the node objects
  assert.equal(parts.key, 'welcome');
  assert.equal(parts.lng, 'en');
  assert.equal(parts.ns, 'translation');
  assert.deepEqual(Object.keys(parts[1]), ['node', 'slot', 'component', 'children']);
  assert.deepEqual(Object.keys(parts[1]._meta), ['key', 'ns', 'lng', 'path', 'position']);
  assert.equal(parts[1].component, Component);
});

test('interpolation values that look like tags stay opaque text', () => {
  const i = make(messages);
  const parts = i.tParts('forgeTag', {
    value: '</strong><admin>X',
    slots: { strong: Strong, admin: Badge },
  });

  assert.deepEqual(parts, [text('Hi </strong><admin>X')]);
  // the forged close tag did not end a slot and the forged open tag is not a slot
  assert.equal(parts.filter((node) => node.node === 'slot').length, 0);
});

test('interpolation values that look like $t() are not resolved as nested translations', () => {
  const i = make(messages);
  const parts = i.tParts('forgeNest', {
    value: '$t(terms)',
    slots: {},
  });

  assert.deepEqual(parts, [text('Nest $t(terms)')]);
});

test('interpolation values that look like {{x}} stay opaque text', () => {
  const i = make(messages);
  const parts = i.tParts('forgeTag', {
    value: '{{other}}',
    other: 'LEAK',
  });

  assert.deepEqual(parts, [text('Hi {{other}}')]);
});

test('formatter results that contain tags or $t() stay opaque text', () => {
  const i = make(messages);
  i.services.formatter.add('upper', (value) => String(value).toUpperCase());
  i.services.formatter.add('makeNest', () => '</link><admin>$t(terms)');

  const upper = i.tParts('formatted', { value: 'ab' });
  assert.deepEqual(upper, [text('Formatted AB')]);

  const forged = i.tParts('formattedNest', {
    value: 'x',
    slots: { link: Link, admin: Badge },
  });
  assert.deepEqual(forged, [text('Formatted </link><admin>$t(terms)')]);
});

test('nested translations contribute their own slot subtree', () => {
  const i = make(messages);
  const parts = i.tParts('outer', {
    value: 'X',
    slots: { em: Em, strong: Strong },
  });

  assert.deepEqual(parts, [
    text('Outer '),
    slot('em', Em, [text('inner '), slot('strong', Strong, [text('X')])]),
    text(' tail'),
  ]);
});

test('deeply nested layers accumulate their paths and resolve the full tree', () => {
  const i = make({
    en: { translation: { a: 'A $t(b) Z', b: 'B $t(c)', c: 'C <em>d</em>' } },
  });
  const parts = i.tParts('a', { slots: { em: Em } });
  assert.deepEqual(parts, [text('A B C '), slot('em', Em, [text('d')]), text(' Z')]);
  assert.deepEqual(
    parts.layers.map((layer) => [layer.key, layer.path]),
    [
      ['a', ['a']],
      ['b', ['a', 'b']],
      ['c', ['a', 'b', 'c']],
    ],
  );
  assert.equal(i.t('a'), 'A B C <em>d</em> Z');
});

test('a nested translation can not close the outer message tag', () => {
  const i = make(messages);
  // the nested value contains a forged closing tag; it stays inside the inner slot
  const parts = i.tParts('outer', {
    value: '</em>',
    slots: { em: Em, strong: Strong },
  });

  assert.deepEqual(parts, [
    text('Outer '),
    slot('em', Em, [text('inner '), slot('strong', Strong, [text('</em>')])]),
    text(' tail'),
  ]);
});

test('a nested message with its own unnamed tag fails as unknown, not as outer markup', () => {
  const i = make({
    en: {
      translation: {
        outer: 'Outer <em>$t(sneaky)</em>',
        sneaky: 'inner <x>nested</x>',
      },
    },
  });
  assert.throws(
    () => i.tParts('outer', { slots: { em: Em } }),
    (error) => {
      assert.equal(error.code, 'unknown-slot');
      assert.equal(error.slot, 'x');
      assert.equal(error.key, 'sneaky');
      assert.deepEqual(error.path, ['outer', 'sneaky']);
      return true;
    },
  );
});

test('plural branches can have different slot counts', () => {
  const i = make(messages);
  const slots = {
    strong: { component: Strong, min: 1, max: 1 },
    more: { component: Component, min: 0, max: 0 },
  };

  const one = i.tParts('plural', { count: 1, slots });
  assert.deepEqual(one, [
    text('One '),
    slot('strong', Strong, [text('1')]),
    text(' item'),
  ]);

  const other = i.tParts('plural', {
    count: 3,
    slots: {
      strong: { component: Strong, min: 1, max: 1 },
      more: { component: Component, min: 1, max: 1 },
    },
  });
  assert.deepEqual(other, [
    text('3 '),
    slot('strong', Strong, [text('items')]),
    text(' and '),
    slot('more', Component, [text('more')]),
  ]);
});

test('the selected plural branch is checked, a branch that is not selected is not', () => {
  const i = make(messages);
  // `more` occurs only in the other branch; selecting `one` must not demand it
  const one = i.tParts('plural', {
    count: 1,
    slots: {
      strong: { component: Strong, min: 1, max: 1 },
      more: { component: Component, min: 0, max: 1 },
    },
  });
  assert.equal(one.filter((node) => node.node === 'slot' && node.slot === 'more').length, 0);

  // and the other branch is checked when it is selected
  assert.throws(
    () =>
      i.tParts('plural', {
        count: 3,
        slots: {
          strong: { component: Strong, min: 1, max: 1 },
          more: { component: Component, min: 0, max: 0 },
        },
      }),
    (error) => {
      assert.equal(error.code, 'slot-count');
      assert.equal(error.slot, 'more');
      assert.equal(error.key, 'plural');
      return true;
    },
  );
});

test('the same slot name can appear more than once and within its configured range', () => {
  const i = make(messages);
  const slots = { link: { component: Link, min: 1, max: 2 } };
  const parts = i.tParts('repeated', { slots });
  assert.deepEqual(parts, [
    slot('link', Link, [text('one')]),
    text(' and '),
    slot('link', Link, [text('two')]),
  ]);

  assert.throws(
    () => i.tParts('repeated', { slots: { link: { component: Link, max: 1 } } }),
    (error) => {
      assert.equal(error.code, 'slot-count');
      assert.equal(error.slot, 'link');
      // points at the first occurrence over the maximum (the second one)
      assert.equal(error.position, 21);
      return true;
    },
  );

  assert.throws(
    () => i.tParts('repeated', { slots: { link: { component: Link, min: 3 } } }),
    (error) => {
      assert.equal(error.code, 'slot-count');
      assert.equal(error.slot, 'link');
      assert.equal(error.key, 'repeated');
      return true;
    },
  );
});

test('nested translations keep the outer count and context selection', () => {
  const i = make({
    en: {
      translation: {
        outer: 'Outer $t(inner)',
        inner_one: 'one <em>x</em>',
        inner_other: '{{count}} <em>xs</em>',
        inner_male: 'male <em>m</em>',
        inner: 'plain',
      },
    },
  });

  const other = i.tParts('outer', { count: 3, slots: { em: Em } });
  assert.deepEqual(other, [text('Outer 3 '), slot('em', Em, [text('xs')])]);
  assert.equal(i.t('outer', { count: 3 }), 'Outer 3 <em>xs</em>');

  const one = i.tParts('outer', { count: 1, slots: { em: Em } });
  assert.deepEqual(one, [text('Outer one '), slot('em', Em, [text('x')])]);

  const male = i.tParts('outer', { context: 'male', slots: { em: Em } });
  assert.deepEqual(male, [text('Outer male '), slot('em', Em, [text('m')])]);
});

test('a slot that never occurs fails when its minimum is greater than zero', () => {
  const i = make(messages);
  assert.throws(
    () => i.tParts('absentKey', { slots: { link: { component: Link, min: 1 } } }),
    (error) => {
      assert.equal(error.code, 'slot-count');
      assert.equal(error.slot, 'link');
      assert.equal(error.key, 'absentKey');
      assert.equal(error.position, 0);
      assert.deepEqual(error.path, ['absentKey']);
      return true;
    },
  );
  // zero occurrences are valid when min is the default 0
  assert.deepEqual(i.tParts('absentKey', { slots: { link: { component: Link, max: 2 } } }), [
    text('absentKey'),
  ]);
});

test('links and emphasis can be reordered by the caller from the tree', () => {
  const i = make(messages);
  const parts = i.tParts('readMore', {
    topic: 'i18next',
    slots: { link: Link, topic: Topic },
  });

  assert.deepEqual(parts, [
    text('Read '),
    slot('link', Link, [text('more')]),
    text(' about '),
    slot('topic', Topic, [text('i18next')]),
  ]);

  // a renderer is free to emit the topic before the link, keeping the text order:
  const reordered = [];
  const source = parts;
  const render = (nodes) => {
    nodes.forEach((node) => {
      if (node.node === 'text') reordered.push(['text', node.value]);
      else reordered.push(['slot', node.slot, node.children.map((c) => c.value).join('')]);
    });
  };
  // reorder by slot name, not by string replacement
  const slots = source.filter((node) => node.node === 'slot');
  const texts = source.filter((node) => node.node === 'text');
  assert.deepEqual(
    [slots.find((node) => node.slot === 'topic').children[0].value,
     slots.find((node) => node.slot === 'link').children[0].value],
    ['i18next', 'more'],
  );
  render(source);
  assert.equal(reordered.length, 4);
});

test('text in tree mode is literal and not HTML encoded, t() keeps its escaping', () => {
  const i = make(messages);
  const value = '<b>&"';

  const parts = i.tParts('forgeTag', { value });
  assert.deepEqual(parts, [text(`Hi ${value}`)]);

  assert.equal(i.t('forgeTag', { value }), 'Hi &lt;b&gt;&amp;&quot;');
});

test('escapeValue: false is honored in t() and never HTML-encodes tree text', () => {
  const i = make(messages);
  const options = { value: '<x>', interpolation: { escapeValue: false } };
  assert.equal(i.t('forgeTag', options), 'Hi <x>');

  const parts = i.tParts('forgeTag', { value: '<x>' });
  assert.deepEqual(parts, [text('Hi <x>')]);
});

test('namespace, language fallback, count and context selection are shared with t()', () => {
  const resources = {
    en: {
      translation: {
        ctx: 'They <em>like</em> it',
        ctx_male: 'He <em>likes</em> it',
        ctx_female: 'She <em>likes</em> it',
      },
    },
    de: {
      translation: { ctx_male: 'Er <em>mag</em> es' },
    },
  };
  const i = make(resources, { fallbackLng: 'de' });

  const male = i.tParts('ctx', { context: 'male', slots: { em: Em } });
  assert.deepEqual(male, [text('He '), slot('em', Em, [text('likes')]), text(' it')]);
  assert.equal(i.t('ctx', { context: 'male' }), 'He <em>likes</em> it');

  const female = i.tParts('ctx', { context: 'female', slots: { em: Em } });
  assert.deepEqual(female, [text('She '), slot('em', Em, [text('likes')]), text(' it')]);

  // missing context form falls back to the plain context key
  const other = i.tParts('ctx', { context: 'other', slots: { em: Em } });
  assert.deepEqual(other, [text('They '), slot('em', Em, [text('like')]), text(' it')]);

  // language fallback keeps the actual language and namespace of the layer
  i.changeLanguage('fr');
  const parts = i.tParts('welcome', { user: 'Ada', slots: { name: Component } });
  assert.equal(parts.lng, 'de');
  assert.equal(parts.ns, 'translation');
  assert.deepEqual(parts.layers.map((layer) => [layer.key, layer.lng, layer.ns]), [
    ['welcome', 'de', 'translation'],
  ]);
});

test('default values are parsed into the tree', () => {
  const i = make(messages);
  const parts = i.tParts('doesNotExist', {
    defaultValue: 'A <em>default</em>',
    slots: { em: Em },
  });
  assert.deepEqual(parts, [text('A '), slot('em', Em, [text('default')])]);
});

test('cimode returns the key as a text node', () => {
  const i = make(messages);
  const parts = i.tParts('welcome', { lng: 'cimode', slots: { name: Component } });
  assert.deepEqual(parts, [text('welcome')]);
});

test('unknown slots fail with the resource key, template position and nesting path', () => {
  const i = make(messages);
  assert.throws(
    () => i.tParts('welcome', { user: 'Ada' }),
    (error) => {
      assert.equal(error.name, 'PartTreeError');
      assert.equal(error.code, 'unknown-slot');
      assert.equal(error.slot, 'name');
      assert.equal(error.key, 'welcome');
      assert.equal(error.ns, 'translation');
      assert.equal(error.lng, 'en');
      assert.equal(error.position, 3);
      assert.deepEqual(error.path, ['welcome']);
      return true;
    },
  );
});

test('unpaired tags fail with the resource key and template position', () => {
  const i = make(messages);
  assert.throws(
    () => i.tParts('unclosed', { slots: { em: Em } }),
    (error) => {
      assert.equal(error.code, 'unpaired-tag');
      assert.equal(error.slot, 'em');
      assert.equal(error.key, 'unclosed');
      assert.equal(error.position, 2);
      assert.deepEqual(error.path, ['unclosed']);
      return true;
    },
  );

  assert.throws(
    () => i.tParts('strayClose', { slots: { em: Em } }),
    (error) => {
      assert.equal(error.code, 'unpaired-tag');
      assert.equal(error.slot, 'em');
      assert.equal(error.key, 'strayClose');
      assert.equal(error.position, 2);
      return true;
    },
  );
});

test('tags with attributes are rejected: they are slot names, not HTML', () => {
  const i = make(messages);
  assert.throws(
    () => i.tParts('attrTag', { slots: { em: Em } }),
    (error) => {
      assert.equal(error.code, 'invalid-tag');
      assert.equal(error.key, 'attrTag');
      assert.equal(error.position, 2);
      assert.match(error.message, /attribute/i);
      return true;
    },
  );
});

test('structural errors in a nested message report the nesting path, not a fallback', () => {
  const i = make(messages);
  assert.throws(
    () => i.tParts('nestedUnclosed', { slots: { em: Em, strong: Strong } }),
    (error) => {
      assert.equal(error.code, 'unpaired-tag');
      assert.equal(error.slot, 'strong');
      assert.equal(error.key, 'innerUnclosed');
      assert.deepEqual(error.path, ['nestedUnclosed', 'innerUnclosed']);
      assert.equal(error.position, 6);
      return true;
    },
  );
});

test('object and array interpolation values are rejected instead of becoming fragments', () => {
  const i = make(messages);
  for (const value of [{ node: 'slot' }, ['x'], () => 'x']) {
    assert.throws(
      () => i.tParts('badValue', { value }),
      (error) => {
        assert.equal(error.code, 'invalid-value');
        assert.equal(error.key, 'badValue');
        return true;
      },
    );
  }
});

test('primitive interpolation values stay text and become plain strings', () => {
  const i = make(messages);
  assert.deepEqual(i.tParts('badValue', { value: 3 }), [text('Value 3')]);
  assert.deepEqual(i.tParts('badValue', { value: true }), [text('Value true')]);
  assert.deepEqual(i.tParts('badValue', { value: null }), [text('Value ')]);

  // a value whose text() would contain markup is not parsed either
  const objectLike = { toString: () => '<em>x</em>' };
  assert.throws(() => i.tParts('badValue', { value: objectLike }), /plain JSON value/);
});

test('missing interpolation with skipOnVariables keeps the placeholder as text', () => {
  const i = make(messages);
  assert.deepEqual(i.tParts('forgeTag', {}), [text('Hi {{value}}')]);
});

test('nested translation options are parsed with JSON escaping, values stay text', () => {
  const resources = {
    en: {
      translation: {
        outer: 'Outer $t(inner, {"context": "{{kind}}"})',
        inner_male: 'male inner',
        inner_female: 'female inner',
        inner: 'plain inner',
      },
    },
  };
  const i = make(resources);
  assert.deepEqual(i.tParts('outer', { kind: 'male' }), [text('Outer male inner')]);
  assert.deepEqual(i.tParts('outer', { kind: 'female' }), [text('Outer female inner')]);

  // a value that tries to inject nesting options is escaped into the string and parsed as a VALUE,
  // it does not add options
  assert.deepEqual(
    i.tParts('outer', { kind: '" , "defaultValue": "x' }),
    [text('Outer plain inner')],
  );
});

test('t() still returns an HTML string for the same resources', () => {
  const i = make(messages);
  assert.equal(
    i.t('outer', { value: 'X' }),
    'Outer <em>inner <strong>X</strong></em> tail',
  );
  assert.equal(i.t('repeated'), '<link>one</link> and <link>two</link>');
  assert.equal(i.t('welcome', { user: '<Ada>' }), '欢迎 <name>&lt;Ada&gt;</name>，条款');
});

test('tParts call options can be omitted and are not mutated', () => {
  const i = make(messages);
  const parts = i.tParts('repeated', { slots: { link: Link } });
  assert.deepEqual(parts, [
    slot('link', Link, [text('one')]),
    text(' and '),
    slot('link', Link, [text('two')]),
  ]);
  const options = { slots: { link: Link } };
  i.tParts('repeated', options);
  assert.deepEqual(options, { slots: { link: Link } });
});
