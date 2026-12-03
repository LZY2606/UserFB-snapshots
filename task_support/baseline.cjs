const assert = require('node:assert/strict');
const load = require('./source-loader.cjs');

(async () => {
  const {translateElement, DOMLocalization, createDocument} = await load();
  const doc = createDocument('<div id="root"><button data-l10n-name="go" title="app">Go</button></div>');
  const root = doc.getElementById('root');
  const original = root.firstChild;
  let clicks = 0;
  original.addEventListener('click', () => clicks++);
  const event = doc.createEvent('Event'); event.initEvent('click', true, true);
  original.dispatchEvent(event);
  assert.equal(clicks, 1);
  translateElement(root, {value: '<button data-l10n-name="go" title="fr">Aller</button>', attributes: null}, {preserveNamed: true});
  const translated = root.firstChild;
  assert.notEqual(translated, original);
  assert.equal(translated.localName, 'button');
  assert.equal(translated.textContent, 'Aller');
  assert.equal(translated.getAttribute('title'), 'fr');
  translated.dispatchEvent(event);
  assert.equal(clicks, 1);
  console.log('BASELINE_NAMED_CLONE listener_calls=1 original_reused=false');

  translateElement(root, {value: '<button data-l10n-name="go">Weiter</button>', attributes: null});
  assert.equal(root.firstChild.textContent, 'Weiter');
  assert.equal(root.firstChild.hasAttribute('title'), false);
  assert.equal(original.getAttribute('title'), 'app');
  console.log('BASELINE_TITLE_REMOVED source_title=app translated_title=absent');

  translateElement(root, {value: '<strong>Hello <em>world</em></strong>', attributes: null});
  assert.equal(root.innerHTML, '<strong>Hello world</strong>');
  assert.equal(Boolean(root.querySelector('em')), false);
  console.log('BASELINE_SHALLOW_OVERLAY nested_em=absent text=Hello_world');

  const l10n = new DOMLocalization([], function* () {});
  const second = doc.createElement('p');
  l10n.applyTranslations([root, second], [
    {value: 'Plain', attributes: [{name:'title', value:'Root'}]},
    {value: 'Second', attributes: [{name:'aria-label', value:'Two'}]}
  ]);
  assert.equal(root.textContent, 'Plain');
  assert.equal(root.getAttribute('title'), 'Root');
  assert.equal(second.textContent, 'Second');
  assert.equal(second.getAttribute('aria-label'), 'Two');
  l10n.applyTranslations([root], [{value:null, attributes:[{name:'title',value:'Retitled'}]}]);
  assert.equal(root.textContent, 'Plain');
  assert.equal(root.getAttribute('title'), 'Retitled');
  console.log('BASELINE_BATCH_AND_NULL_VALUE roots=2 text_preserved=true');

  for (const order of ['outer-first', 'inner-first']) {
    const nestedDoc = createDocument('<div id="outer" data-l10n-id="outer"><button data-l10n-id="inner" data-l10n-name="inner" title="app">Own content</button></div>');
    const outer = nestedDoc.getElementById('outer');
    const inner = outer.firstChild;
    const collected = l10n.getTranslatables(outer);
    assert.equal(collected.includes(inner), true);
    const outerMessage = {value:'<button data-l10n-name="inner" title="outer">Outer text</button>',attributes:null};
    const innerMessage = {value:null,attributes:[{name:'title',value:'self'}]};
    const elements = order === 'outer-first' ? [outer,inner] : [inner,outer];
    const messages = order === 'outer-first' ? [outerMessage,innerMessage] : [innerMessage,outerMessage];
    l10n.applyTranslations(elements,messages);
    assert.notEqual(outer.firstChild, inner);
    assert.equal(inner.parentNode, null);
    assert.equal(outer.firstChild.getAttribute('title'), 'outer');
  }
  console.log('BASELINE_NESTED_ROOT_REFERENCES orders=2 original_detached=true visible_title=outer');
  console.log('BASELINE_OK assertions=25');
})().catch(error => { console.error(error); process.exitCode = 1; });
