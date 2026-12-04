'use strict';

const { test } = require('node:test');
const assert = require('node:assert/strict');
const path = require('node:path');

// Build the real src/ tree through the provided build pipeline, then drive
// Moon.compile + the generated render functions and event handlers.
const Moon = require(path.resolve('task_support/build.cjs'))();
Moon.config.silent = true;
global.Moon = Moon;
const m = Moon.util.m;

const makeInstance = function(data) {
  return new Moon({ data: data });
};

const render = function(vm, template) {
  return Moon.compile(template).call(vm, m);
};

const notifySpy = function(vm) {
  const notified = [];
  const original = vm.$observer.notify.bind(vm.$observer);
  vm.$observer.notify = function(key, val) {
    if(key) {
      notified.push(key);
    }
    return original(key, val);
  };
  return notified;
};

// Locates an attribute value the same way the compiler diagnostics must:
// offsets are measured against the raw template, quotes excluded.
const locateValue = function(template, attrName) {
  const marker = attrName + '=';
  const markerAt = template.indexOf(marker);
  const quote = template.charAt(markerAt + marker.length);
  const start = markerAt + marker.length + 1;
  const end = template.indexOf(quote, start);
  let line = 1;
  let lineStart = 0;
  for(let i = 0; i < start; i++) {
    if(template.charCodeAt(i) === 10) {
      line++;
      lineStart = i + 1;
    }
  }
  return {
    expression: template.slice(start, end),
    start: start,
    end: end,
    line: line,
    column: start - lineStart + 1
  };
};

test('m-model on m-for aliases writes back through the collection slots', () => {
  const vm = makeInstance({
    rows: [{ name: 'first' }, { name: 'second' }]
  });

  // Member binding: row.name must resolve to rows[i].name per instance
  const tree = render(vm, '<div><input m-for="row, i in rows" m-model="row.name"></div>');
  assert.equal(tree.children[0].props.dom.value, 'first');
  assert.equal(tree.children[1].props.dom.value, 'second');

  tree.children[0].meta.eventListeners.input[0]({ target: { value: 'edited' } });
  assert.equal(vm.get('rows')[0].name, 'edited');
  assert.equal(vm.get('rows')[1].name, 'second');

  // Bare alias binding replaces the array slot instead of mutating a local
  const bare = render(vm, '<div><input m-for="row, i in rows" m-model="row"></div>');
  const replacement = { name: 'replaced' };
  bare.children[1].meta.eventListeners.input[0]({ target: { value: replacement } });
  assert.equal(vm.get('rows')[1], replacement);
  assert.deepEqual(vm.get('rows')[0], { name: 'edited' });
  assert.equal(vm.$data.row, undefined);
});

test('nested loops write back along instance slots and notify the real data root', () => {
  const vm = makeInstance({
    groups: [
      { rows: [{ name: 'g0r0' }, { name: 'g0r1' }] },
      { rows: [{ name: 'g1r0' }] }
    ]
  });
  const notified = notifySpy(vm);

  const template = '<div><div m-for="group, gi in groups">'
    + '<input m-for="row, ri in group.rows" m-model="row.name"></div></div>';
  const tree = render(vm, template);
  const inner = tree.children[0].children[1];
  assert.equal(inner.props.dom.value, 'g0r1');

  inner.meta.eventListeners.input[0]({ target: { value: 'nested-edit' } });
  assert.equal(vm.get('groups')[0].rows[1].name, 'nested-edit');
  assert.equal(vm.get('groups')[0].rows[0].name, 'g0r0');
  assert.equal(vm.get('groups')[1].rows[0].name, 'g1r0');

  // The notified root is the genuine data root, never a synthesized alias
  assert.ok(notified.indexOf('groups') !== -1);
  assert.equal(notified.indexOf('group'), -1);
  assert.equal(notified.indexOf('row'), -1);
  assert.equal(vm.$data.group, undefined);
  assert.equal(vm.$data.row, undefined);

  // Same-name inner alias shadows the outer alias: writes hit the inner slot
  const shadowData = { rows: [{ name: 'outer-0' }, { name: 'outer-1' }] };
  const shadowVm = makeInstance(shadowData);
  const shadow = render(shadowVm,
    '<div><div m-for="row, i in rows">'
    + '<input m-for="row, j in rows" m-model="row.name"></div></div>');
  shadow.children[1].children[0].meta.eventListeners.input[0]({ target: { value: 'inner-wins' } });
  assert.equal(shadowVm.get('rows')[0].name, 'inner-wins');
  assert.equal(shadowVm.get('rows')[1].name, 'outer-1');
});

test('string keys stay atomic and dynamic bracket variables resolve at event time', () => {
  const vm = makeInstance({
    map: {
      'a.b c': { val: 'x' },
      "it's.q": { val: 'w' }
    },
    rows: [{ n: 0 }, { n: 1 }],
    idx: 0
  });

  // Dots and spaces inside a quoted key are one property, never split
  const dotted = render(vm, '<input m-model="map[\'a.b c\'].val">');
  assert.equal(dotted.props.dom.value, 'x');
  dotted.meta.eventListeners.input[0]({ target: { value: 'y' } });
  assert.equal(vm.get('map')['a.b c'].val, 'y');
  assert.equal(vm.get('map')['a.b'], undefined);

  // Escaped quote inside a single-quoted string key
  const escaped = render(vm, '<input m-model="map[\'it\\\'s.q\'].val">');
  assert.equal(escaped.props.dom.value, 'w');
  escaped.meta.eventListeners.input[0]({ target: { value: 'v' } });
  assert.equal(vm.get('map')["it's.q"].val, 'v');

  // Dynamic bracket key is evaluated when the event arrives
  const dynamic = render(vm, '<input m-model="rows[idx].n">');
  dynamic.meta.eventListeners.input[0]({ target: { value: 99 } });
  assert.equal(vm.get('rows')[0].n, 99);
  assert.equal(vm.get('rows')[1].n, 1);

  vm.set('idx', 1);
  const rerendered = render(vm, '<input m-model="rows[idx].n">');
  rerendered.meta.eventListeners.input[0]({ target: { value: 77 } });
  assert.equal(vm.get('rows')[1].n, 77);
  assert.equal(vm.get('rows')[0].n, 99);

  // Bracket dot-member chain: the chain object is walked once at event time
  const chainVm = makeInstance({
    keys: { inner: { label: 'k1' } },
    map: { k1: 'v1', k2: 'v2' }
  });
  const chain = render(chainVm, '<input m-model="map[keys.inner.label]">');
  assert.equal(chain.props.dom.value, 'v1');
  chain.meta.eventListeners.input[0]({ target: { value: 'v1b' } });
  assert.equal(chainVm.get('map').k1, 'v1b');
  assert.equal(chainVm.get('map').k2, 'v2');

  // A chain whose head is a loop alias resolves through the loop scope
  const loopChainVm = makeInstance({
    rows: [{ key: { name: 'a' } }, { key: { name: 'b' } }],
    map: { a: 1, b: 2 }
  });
  const loopChain = render(loopChainVm,
    '<div><input m-for="row, i in rows" m-model="map[row.key.name]"></div>');
  assert.equal(loopChain.children[0].props.dom.value, 1);
  loopChain.children[1].meta.eventListeners.input[0]({ target: { value: 22 } });
  assert.equal(loopChainVm.get('map').b, 22);
  assert.equal(loopChainVm.get('map').a, 1);

  // Assignment performs a single member walk, not repeated reads
  let reads = 0;
  const item = { name: 'once' };
  const walkVm = makeInstance({ bag: {} });
  Object.defineProperty(walkVm.$data.bag, 'item', {
    configurable: true,
    enumerable: true,
    get() {
      reads++;
      return item;
    }
  });
  const walk = render(walkVm, '<input m-model="bag.item.name">');
  reads = 0;
  walk.meta.eventListeners.input[0]({ target: { value: 'twice' } });
  assert.equal(reads, 1);
  assert.equal(item.name, 'twice');
});

test('legacy bare root, numeric bracket, checkbox and radio bindings keep working', () => {
  const vm = makeInstance({
    title: 'A',
    rows: [{ name: 'first' }],
    done: false,
    pick: 'b'
  });

  const root = render(vm, '<input m-model="title">');
  assert.equal(root.props.dom.value, 'A');
  root.meta.eventListeners.input[0]({ target: { value: 'B' } });
  assert.equal(vm.get('title'), 'B');

  // Non-negative integer literal bracket member
  const numeric = render(vm, '<input m-model="rows[0].name">');
  assert.equal(numeric.props.dom.value, 'first');
  numeric.meta.eventListeners.input[0]({ target: { value: 'second' } });
  assert.equal(vm.get('rows')[0].name, 'second');

  // Whitespace inside brackets is tolerated
  const spaced = render(vm, '<input m-model="rows[ 0 ].name">');
  assert.equal(spaced.props.dom.value, 'second');

  // checkbox checked binding
  const checkbox = render(vm, '<input type="checkbox" m-model="done">');
  assert.equal(checkbox.props.dom.checked, false);
  checkbox.meta.eventListeners.change[0]({ target: { checked: true } });
  assert.equal(vm.get('done'), true);

  // radio value selection
  const radio = render(vm, '<input type="radio" value="b" m-model="pick">');
  assert.equal(radio.props.dom.checked, true);
  radio.meta.eventListeners.change[0]({ target: { checked: true } });
  assert.equal(vm.get('pick'), 'b');
});

test('Moon.compile rejects non-writable targets with raw-template diagnostics', () => {
  const invalid = [
    '<input m-model="save() + 1">',
    '<input m-model="a + b">',
    '<input m-model="a?.b">',
    '<input m-model="this.x">',
    '<input m-model="123">',
    '<input m-model="a.">',
    '<input m-model="a[-1]">',
    '<input m-model="a[b.]">',
    '<input m-model="">',
    '<div><input m-for="row, i in rows" m-model="i"></div>'
  ];

  for(const template of invalid) {
    const expected = locateValue(template, 'm-model');
    assert.throws(() => Moon.compile(template), (err) => {
      return err instanceof SyntaxError
        && err.code === 'MOON_INVALID_MODEL'
        && err.expression === expected.expression
        && err.start === expected.start
        && err.end === expected.end
        && err.line === expected.line
        && err.column === expected.column
        && template.slice(err.start, err.end) === err.expression;
    }, `expected MOON_INVALID_MODEL for ${template}`);
  }

  // CRLF: the CR occupies one offset unit; entities/whitespace stay raw,
  // so positions point into the original template text.
  const crlf = '<div>\r\n  &amp; <input m-model="x + 1"></div>';
  const crlfExpected = locateValue(crlf, 'm-model');
  assert.throws(() => Moon.compile(crlf), (err) => {
    return err instanceof SyntaxError
      && err.code === 'MOON_INVALID_MODEL'
      && err.expression === crlfExpected.expression
      && err.start === crlfExpected.start
      && err.end === crlfExpected.end
      && err.line === crlfExpected.line
      && err.column === crlfExpected.column;
  });

  // Multiple invalid targets: the first one in template order is reported
  assert.throws(() => Moon.compile('<input m-model="a()"><input m-model="b()">'),
    (err) => err.code === 'MOON_INVALID_MODEL' && err.expression === 'a()');

  // Valid templates still compile to a callable render function
  const fn = Moon.compile('<div><input m-for="row, i in rows" m-model="row.name"></div>');
  assert.equal(typeof fn, 'function');
  const vm = makeInstance({ rows: [{ name: 'ok' }] });
  const tree = fn.call(vm, m);
  assert.equal(tree.children[0].props.dom.value, 'ok');

  // Compilation never executes model functions or getters
  const getterVm = makeInstance({});
  let touched = false;
  Object.defineProperty(getterVm.$data, 'sneaky', {
    configurable: true,
    enumerable: true,
    get() {
      touched = true;
      return { name: 'z' };
    }
  });
  Moon.compile('<input m-model="sneaky.name">');
  assert.equal(touched, false);
});
