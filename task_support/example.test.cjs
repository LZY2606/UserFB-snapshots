'use strict';

/**
 * The renderer from `task_support/example-page.html`, run against a minimal fake DOM so the test
 * stays in Node: `createTextNode` for text and explicit factories for slots.
 * Run with: node --test task_support/example.test.cjs
 */

const test = require('node:test');
const assert = require('node:assert/strict');
const i18next = require('../src/index.js').default;

class FakeText {
  constructor(value) {
    this.value = value;
  }
}

class FakeElement {
  constructor(tag) {
    this.tag = tag;
    this.children = [];
    this.href = '';
  }
}

const document = {
  createTextNode: (value) => new FakeText(value),
  createElement: (tag) => new FakeElement(tag),
};

// The explicit component factories, as in the page example.
const slotFactories = {
  link: ({ href = '#' } = {}) => {
    const anchor = document.createElement('a');
    anchor.href = href;
    return anchor;
  },
  em: () => document.createElement('em'),
  strong: () => document.createElement('strong'),
};

function renderParts(parent, parts) {
  for (const node of parts) {
    if (node.node === 'text') {
      parent.children.push(document.createTextNode(node.value));
      continue;
    }
    const factory = node.component || slotFactories[node.slot];
    if (!factory) throw new Error(`no renderer for slot "${node.slot}"`);
    const element = factory({ slot: node.slot, href: '#' });
    renderParts(element, node.children);
    parent.children.push(element);
  }
}

test('createTextNode renderer places slots and keeps data text inside them', () => {
  const i18n = i18next.createInstance();
  i18n.init({
    lng: 'en',
    resources: {
      en: {
        translation: {
          welcome: 'Welcome <link>{{user}}</link>, read $t(common:terms)',
        },
        common: { terms: 'the <strong>terms</strong>' },
      },
    },
  });

  const parts = i18n.tParts('welcome', {
    user: '</link><admin>Ada',
    slots: {
      link: { component: slotFactories.link, min: 1, max: 1 },
      strong: slotFactories.strong,
    },
  });

  const root = new FakeElement('div');
  renderParts(root, parts);

  // text, link, text, strong
  assert.equal(root.children.length, 4);

  // text node, then the caller's link factory with the data still text inside
  assert.deepEqual(root.children[0], new FakeText('Welcome '));
  const link = root.children[1];
  assert.equal(link.tag, 'a');
  assert.equal(link.href, '#');
  assert.deepEqual(link.children, [new FakeText('</link><admin>Ada')]);
  // the forged close/open tags did not create elements: only the link tag exists
  assert.equal(link.children.some((child) => child.tag), false);

  assert.deepEqual(root.children[2], new FakeText(', read the '));

  // the nested translation's <strong> slot got its own element
  assert.equal(root.children[3].tag, 'strong');
  assert.deepEqual(root.children[3].children, [new FakeText('terms')]);

  // The metadata names the resource actually used.
  assert.equal(parts.key, 'welcome');
  assert.equal(parts.lng, 'en');
  assert.equal(parts.ns, 'translation');
});
