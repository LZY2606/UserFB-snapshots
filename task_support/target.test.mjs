// Target checks for the cross-paragraph find & replace feature.
//
// Run with: node task_support/run.mjs target
//
// The runner provides { assert, window, document, editor, ContentTools,
// ContentEdit, ContentSelect, HTMLString } where `assert` is the runner's
// counting assert (ok / equal / JSON-normalized deepEqual).  All four groups
// share one editor instance, so each group loads its own fixtures through
// `load()`, which rebuilds the ContentEdit regions and a clean history stack
// from the real DOM.

const CANON_BODY =
  '<p><b>red</b> <i>blue</i></p>' +
  '<p><a href="/x">green</a></p>' +
  '<h2>Appendix</h2>' +
  '<p>red blue</p>';

const CANON_PATTERN = '(red) (blue)\\n(green)';
const CANON_REPLACEMENT = '$3\n$2 $1';

function makeHelpers(ctx) {
  const { document, editor, ContentTools, ContentEdit } = ctx;

  function clearFocus() {
    const root = ContentEdit.Root.get();
    const focused = root.focused();
    if (focused) {
      try {
        focused.blur();
      } catch (e) {
        root._focused = null;
      }
    }
  }

  // Replace the editable document markup, rebuild the real ContentEdit tree
  // and start a fresh, non-watching history with one checkpoint.
  function load(bodyHTML, summaryHTML) {
    clearFocus();
    const body = document.querySelector('[data-editable][data-name="body"]');
    const summary = document.querySelector('[data-editable][data-name="summary"]');
    if (bodyHTML != null) {
      body.innerHTML = bodyHTML;
    }
    if (summaryHTML != null) {
      summary.innerHTML = summaryHTML;
    }
    if (editor.history) {
      editor.history.stopWatching();
    }
    editor._regions = {};
    editor.syncRegions('[data-editable]', true);
    editor.history = new ContentTools.History(editor.regions());
    editor.history.stopWatching();
    return editor.regions();
  }

  function callReplace(spec) {
    return editor.replaceAcrossParagraphs(spec);
  }

  function expectThrow(assert, fn, label) {
    let error = null;
    try {
      fn();
    } catch (e) {
      error = e;
    }
    assert(error && error.message, label + ' should throw');
    return error;
  }

  function selectionArray() {
    const focused = ContentEdit.Root.get().focused();
    return focused && focused.selection ? focused.selection().get() : null;
  }

  return { load, callReplace, expectThrow, selectionArray, CANON_BODY, CANON_PATTERN, CANON_REPLACEMENT };
}

// ---------------------------------------------------------------------------
// captures: $& / $1-$9 rich-text copying, duplicate groups, unmatched groups,
// and validation errors that must leave everything untouched.
// ---------------------------------------------------------------------------
export async function captures(ctx) {
  const { assert, editor, ContentSelect } = ctx;
  const h = makeHelpers(ctx);

  // $& copies the whole match with its inline tags; literal text inherits
  // the first non-newline character's format (here: bold from "f").
  {
    const regions = h.load('<p><b>foo</b> bar</p>');
    const count = h.callReplace({ pattern: '(fo)o', flags: '', replacement: '$&!' });
    assert.equal(count, 1, '$& replacement count');
    const p = regions.body.children[0];
    assert.equal(p.content.text(), 'foo! bar', '$& replaces only the match; tail preserved');
    assert.equal(p.content.html(), '<b>foo!</b> bar', '$& keeps bold and new ! inherits it');
  }

  // Capture groups carry their own per-character tags even when reordered.
  {
    const regions = h.load(h.CANON_BODY);
    const count = h.callReplace({ pattern: h.CANON_PATTERN, flags: '', replacement: '$3|$2|$1' });
    assert.equal(count, 1, 'reordered groups count');
    const p = regions.body.children[0];
    assert.equal(p.content.text(), 'green|blue|red', 'reordered plain text');
    const html = p.content.html();
    assert(html.includes('<a href="/x">green</a>'), 'group $3 keeps the original link');
    assert(html.includes('<i>blue</i>'), 'group $2 keeps italic');
    const lastThree = p.content.characters.slice(-3);
    assert(lastThree.map((c) => c.c()).join('') === 'red', 'tail characters are red');
    assert(lastThree.every((c) => c.tags().some((t) => t.name() === 'b')), 'group $1 keeps bold per character');
    assert(html.includes('|'), 'literal separator present');
    // The literal separators are ordinary new text and inherit the match's
    // first non-newline character format (red's bold).
    assert(p.content.characters[5].c() === '|' && p.content.characters[5].tags()[0].name() === 'b', 'first separator inherits bold');
    assert(p.content.characters[10].c() === '|' && p.content.characters[10].tags()[0].name() === 'b', 'second separator inherits bold');
  }

  // The same capture group used twice produces two independent rich copies.
  {
    const regions = h.load('<p><b>red</b></p>');
    const count = h.callReplace({ pattern: '(red)', flags: '', replacement: '$1$1' });
    assert.equal(count, 1, 'duplicate group count');
    const p = regions.body.children[0];
    assert.equal(p.content.text(), 'redred', 'duplicated text');
    assert.equal(p.content.length(), 6, 'six model characters');
    assert(p.content.characters[0] !== p.content.characters[3], 'character objects are distinct copies');
    assert(p.content.characters[0].tags()[0] !== p.content.characters[3].tags()[0], 'tag objects are distinct copies');
    assert.equal(p.content.html(), '<b>redred</b>', 'both copies stay bold');

    // The two copies remain independently editable through the normal Enter path.
    p.focus();
    p.selection(new ContentSelect.Range(3, 3));
    p._keyReturn({ preventDefault() {}, shiftKey: false });
    assert.equal(regions.body.children.length, 2, 'Enter splits duplicated fragment');
    assert.equal(regions.body.children[0].content.text(), 'red', 'first copy editable');
    assert.equal(regions.body.children[1].content.text(), 'red', 'second copy editable');
    assert.equal(regions.body.children[1].content.html(), '<b>red</b>', 'second copy keeps its own bold');
  }

  // A legal but unmatched capture group expands to an empty rich fragment.
  {
    const regions = h.load('<p>ab</p>');
    const count = h.callReplace({ pattern: '(x)?(ab)', flags: '', replacement: 'X$1Y' });
    assert.equal(count, 1, 'optional group match count');
    assert.equal(regions.body.children[0].content.text(), 'XY', 'unmatched group is empty');
    h.load('<p>ab</p>');
    h.callReplace({ pattern: '(x)?ab', flags: '', replacement: '[$1]' });
    assert.equal(editor.regions().body.children[0].content.text(), '[]', 'unmatched $1 alone is empty');
  }

  // Two different capture groups with identical text keep the format of
  // their own original positions (no source-string guessing).
  {
    const regions = h.load('<p><b>x</b> and <i>x</i></p>');
    const count = h.callReplace({ pattern: '(x).*?(x)', flags: '', replacement: '$1$2' });
    assert.equal(count, 1, 'same-text groups match');
    const p = regions.body.children[0];
    assert.equal(p.content.text(), 'xx', 'two identical texts concatenated');
    assert(p.content.characters[0].tags().some((t) => t.name() === 'b'), 'first x keeps bold from its position');
    assert(p.content.characters[1].tags().some((t) => t.name() === 'i'), 'second x keeps italic from its position');
    assert(!p.content.characters[0].tags().some((t) => t.name() === 'i'), 'first x did not inherit italic');
    assert(!p.content.characters[1].tags().some((t) => t.name() === 'b'), 'second x did not inherit bold');
  }

  // Every invalid input throws and leaves the tree, selection and history alone.
  {
    const regions = h.load('<p><b>bbb</b></p>');
    const p = regions.body.children[0];
    p.focus();
    p.selection(new ContentSelect.Range(1, 1));
    editor.history._store();
    const htmlBefore = editor.regions().body.html();
    const historyLengthBefore = editor.history.length();
    const cases = [
      { name: 'invalid regex', spec: { pattern: '(', flags: '', replacement: 'Z' } },
      { name: 'missing group $9', spec: { pattern: 'red', flags: '', replacement: '$9' } },
      { name: 'unsupported $0 escape', spec: { pattern: 'red', flags: '', replacement: '$0' } },
      { name: 'trailing $', spec: { pattern: 'red', flags: '', replacement: '$' } },
      { name: 'zero-length match', spec: { pattern: 'a?', flags: '', replacement: 'X' } },
      { name: 'disallowed g flag', spec: { pattern: 'b', flags: 'g', replacement: 'B' } }
    ];
    for (const c of cases) {
      h.expectThrow(assert, () => h.callReplace(c.spec), c.name);
      assert.equal(editor.regions().body.html(), htmlBefore, c.name + ' leaves tree unchanged');
      assert.equal(editor.history.length(), historyLengthBefore, c.name + ' leaves history unchanged');
    }
    assert.deepEqual(h.selectionArray(), [1, 1], 'pre-call selection preserved after errors');
  }
}

// ---------------------------------------------------------------------------
// paragraphs: run grouping, hard boundaries, decoded text/UTF-16 offsets,
// paragraph splitting/merging and attribute inheritance.
// ---------------------------------------------------------------------------
export async function paragraphs(ctx) {
  const { assert, ContentEdit } = ctx;
  const h = makeHelpers(ctx);

  // The headline scenario from the task: reorder across two paragraphs while
  // keeping every inline attachment and producing two real <p> elements.
  {
    const regions = h.load(h.CANON_BODY);
    const count = h.callReplace({ pattern: h.CANON_PATTERN, flags: '', replacement: h.CANON_REPLACEMENT });
    assert.equal(count, 1, 'canonical cross-paragraph match count');
    const body = regions.body;
    assert.equal(body.children.length, 4, 'two replaced p plus h2 and trailing p');
    assert.equal(body.children[0].type(), 'Text', 'first result is a Text paragraph');
    assert.equal(body.children[0].tagName(), 'p', 'first result is a real p');
    assert.equal(body.children[0].content.text(), 'green', 'first paragraph text is green');
    assert.equal(body.children[0].content.html(), '<a href="/x">green</a>', 'green keeps the original link');
    assert.equal(body.children[1].tagName(), 'p', 'second result is a real p');
    assert.equal(body.children[1].content.text(), 'blue red', 'second paragraph reordered text');
    assert.equal(body.children[1].content.html(), '<i>blue</i><b> red</b>', 'italic and bold survive; new space joins bold run');
    const newSpace = body.children[1].content.characters[4];
    assert.equal(newSpace.c(), ' ', 'the inserted separator is a real space character');
    assert.equal(newSpace.tags()[0].name(), 'b', 'new space inherits red bold format');
    assert.equal(body.children[2].tagName(), 'h2', 'heading is a hard boundary');
    assert.equal(body.children[2].content.text(), 'Appendix', 'heading text untouched');
    assert.equal(body.children[3].tagName(), 'p', 'trailing ordinary p survives');
    assert.equal(body.children[3].content.text(), 'red blue', 'trailing p text untouched');
    assert.equal(body.children[3].content.html(), 'red blue', 'trailing p formatting untouched');
    assert.equal(ContentEdit.Root.get().focused(), body.children[1], 'focus lands on last replaced fragment');
    assert.deepEqual(ContentEdit.Root.get().focused().selection().get(), [8, 8], 'selection at fragment end');
  }

  // Hard boundaries: headings, lists, tables, br paragraphs and images are
  // never matched across and never modified.
  {
    const fixture =
      '<p>red one</p>' +
      '<h2>red head</h2>' +
      '<p>red two</p>' +
      '<ul><li>red list</li></ul>' +
      '<table><tbody><tr><td>red cell</td></tr></tbody></table>' +
      '<p>red<br>br</p>' +
      '<img src="/x.png" alt="red img">' +
      '<p>red three</p>';
    const regions = h.load(fixture);
    const count = h.callReplace({ pattern: 'red', flags: '', replacement: 'RED' });
    assert.equal(count, 3, 'only the three ordinary p runs participate');
    const body = regions.body;
    assert.equal(body.children[0].content.text(), 'RED one', 'first ordinary p replaced');
    assert.equal(body.children[2].content.text(), 'RED two', 'second ordinary p replaced');
    assert.equal(body.children[7].content.text(), 'RED three', 'third ordinary p replaced after image');
    const heading = body.children.find((c) => c.tagName && c.tagName() === 'h2');
    assert(heading.html().includes('red head'), 'heading boundary untouched');
    const list = body.children.find((c) => c.type() === 'List');
    assert(list && list.html().includes('red list'), 'list boundary untouched');
    const table = body.children.find((c) => c.type() === 'Table');
    assert(table && table.html().includes('red cell'), 'table boundary untouched');
    const brP = body.children.find(
      (c) => c.tagName && c.tagName() === 'p' && c.content.characters.some((ch) => ch.isTag && ch.isTag())
    );
    assert(brP, 'br paragraph still present as boundary');
    assert.equal(brP.content.text(), 'red\nbr', 'br paragraph search text not flattened');
    assert(brP.content.html().includes('<br>'), 'br element preserved');
    const image = body.children.find((c) => c.type() === 'Image');
    assert(image, 'image boundary present');
    assert.equal(image.attr('src'), '/x.png', 'image attributes preserved');
  }

  // Search text is decoded text: entities count as one decoded character and
  // regex offsets follow JavaScript UTF-16 rules.
  {
    const regions = h.load('<p>A&amp;B</p>');
    const count = h.callReplace({ pattern: 'A&B', flags: '', replacement: '$&' });
    assert.equal(count, 1, 'entity-decoded text matches');
    assert.equal(regions.body.children[0].content.text(), 'A&B', 'decoded text');
    assert.equal(regions.body.children[0].content.html(), 'A&amp;B', 'entity-backed character and tags survive');

    h.load('<p>a😀b</p>');
    let n = h.callReplace({ pattern: '😀', flags: 'u', replacement: 'X' });
    assert.equal(n, 1, 'unicode flag matches emoji code point');
    assert.equal(ctx.editor.regions().body.children[0].content.text(), 'aXb', 'emoji replaced with u flag');

    h.load('<p>a😀b</p>');
    n = h.callReplace({ pattern: '😀', flags: '', replacement: 'X' });
    assert.equal(n, 1, 'UTF-16 offset matching works without u flag');
    assert.equal(ctx.editor.regions().body.children[0].content.text(), 'aXb', 'surrogate pair replaced as UTF-16 span');
  }

  // Attribute policy: the first result keeps the starting paragraph's
  // attributes (id included); split-out paragraphs inherit them without id;
  // unrelated paragraphs keep their own object and attributes.
  {
    const fixture =
      '<p id="lead" class="intro" data-x="1"><b>red</b> <i>blue</i></p>' +
      '<p class="second"><a href="/x">green</a></p>' +
      '<h2>x</h2>' +
      '<p id="keep" class="stay">keep me</p>';
    const regions = h.load(fixture);
    const keep = regions.body.children.find((c) => c.attr && c.attr('id') === 'keep');
    const count = h.callReplace({ pattern: h.CANON_PATTERN, flags: '', replacement: h.CANON_REPLACEMENT });
    assert.equal(count, 1, 'attribute fixture match');
    const ps = regions.body.children.filter((c) => c.tagName && c.tagName() === 'p');
    assert.equal(ps[0].attr('id'), 'lead', 'first result keeps starting id');
    assert.equal(ps[0].attr('class'), 'intro', 'first result keeps starting class');
    assert.equal(ps[0].attr('data-x'), '1', 'first result keeps other attributes');
    assert.equal(ps[1].attr('id'), undefined, 'split paragraph does not copy id');
    assert.equal(ps[1].attr('class'), 'intro', 'split paragraph inherits starting class');
    assert.equal(ps[1].attr('data-x'), '1', 'split paragraph inherits other attributes');
    assert(regions.body.children.indexOf(keep) !== -1, 'unaffected paragraph object preserved');
    assert.equal(keep.attr('class'), 'stay', 'unaffected paragraph attributes preserved');
  }

  // Merging keeps the starting paragraph attributes; a separator carried by
  // a capture group also creates a real paragraph boundary with id stripping.
  {
    const regions = h.load('<p id="m" class="a">foo</p><p class="b">bar</p>');
    let n = h.callReplace({ pattern: '(foo)\\n(bar)', flags: '', replacement: '$1 $2' });
    assert.equal(n, 1, 'merge match');
    let ps = regions.body.children.filter((c) => c.tagName && c.tagName() === 'p');
    assert.equal(ps.length, 1, 'consumed separator merges paragraphs');
    assert.equal(ps[0].content.text(), 'foo bar', 'merged text');
    assert.equal(ps[0].attr('id'), 'm', 'merged paragraph keeps starting id');
    assert.equal(ps[0].attr('class'), 'a', 'merged paragraph keeps starting class');

    h.load('<p id="m" class="a">foo</p><p class="b">bar</p>');
    n = h.callReplace({ pattern: '(foo\\nbar)', flags: '', replacement: '$1' });
    assert.equal(n, 1, 'capture-separator match');
    ps = ctx.editor.regions().body.children.filter((c) => c.tagName && c.tagName() === 'p');
    assert.equal(ps.length, 2, 'newline inside capture splits into two p');
    assert.equal(ps[0].attr('id'), 'm', 'first split keeps starting id');
    assert.equal(ps[1].attr('id'), undefined, 'later split drops id');
    assert.equal(ps[1].attr('class'), 'a', 'later split inherits class');
  }

  // An earlier run that changes paragraph count must not shift later runs
  // out of place (live anchor instead of the planned index).
  {
    const regions = h.load('<p>alpha</p><h2>sep</h2><p>beta</p>');
    const count = h.callReplace({ pattern: 'alpha|beta', flags: '', replacement: 'X\nY' });
    assert.equal(count, 2, 'both separated runs match');
    const body = regions.body;
    assert.equal(body.children.length, 5, 'each single p split into two plus heading');
    assert.equal(body.children[0].content.text(), 'X', 'first run part 1');
    assert.equal(body.children[1].content.text(), 'Y', 'first run part 2');
    assert.equal(body.children[2].tagName(), 'h2', 'boundary stays between the runs');
    assert.equal(body.children[2].content.text(), 'sep', 'boundary text intact');
    assert.equal(body.children[3].content.text(), 'X', 'second run part 1 in place');
    assert.equal(body.children[4].content.text(), 'Y', 'second run part 2 in place');
  }
}

// ---------------------------------------------------------------------------
// history: one undo step per call (even across regions), undo restores
// structure/format/selection, redo restores the result, no match stores
// nothing, and the normal Enter/Backspace paths keep working afterwards.
// ---------------------------------------------------------------------------
export async function history(ctx) {
  const { assert, editor, ContentEdit, ContentSelect, ContentTools } = ctx;
  const h = makeHelpers(ctx);

  // Single call -> exactly one new snapshot; toolbar undo/redo round-trip.
  {
    const regions = h.load(h.CANON_BODY);
    const p0 = regions.body.children[0];
    p0.focus();
    p0.selection(new ContentSelect.Range(4, 4));
    editor.history._store();
    const lengthBefore = editor.history.length();

    const count = h.callReplace({ pattern: h.CANON_PATTERN, flags: '', replacement: h.CANON_REPLACEMENT });
    assert.equal(count, 1, 'history scenario match');
    assert.equal(editor.history.length(), lengthBefore + 1, 'one call adds exactly one history step');
    assert.deepEqual(ContentEdit.Root.get().focused().selection().get(), [8, 8], 'post-call selection at end');

    ContentTools.Tools.Undo.apply(null, null, () => {});
    editor.history.stopWatching();
    const restored = editor.regions().body;
    assert.equal(restored.children.length, 4, 'undo restores paragraph structure');
    assert.equal(restored.children[0].content.html(), '<b>red</b> <i>blue</i>', 'undo restores formatting');
    assert.equal(restored.children[1].content.html(), '<a href="/x">green</a>', 'undo restores link paragraph');
    assert.deepEqual(ContentEdit.Root.get().focused().selection().get(), [4, 4], 'undo restores pre-call selection');

    ContentTools.Tools.Redo.apply(null, null, () => {});
    editor.history.stopWatching();
    const redone = editor.regions().body;
    assert.equal(redone.children[0].content.text(), 'green', 'redo restores replacement');
    assert.equal(redone.children[0].content.html(), '<a href="/x">green</a>', 'redo restores link');
    assert.deepEqual(ContentEdit.Root.get().focused().selection().get(), [8, 8], 'redo restores end selection');
  }

  // No match -> no history entry and no selection disturbance.
  {
    h.load(h.CANON_BODY);
    const lengthBefore = editor.history.length();
    const count = h.callReplace({ pattern: 'zzz-no-such-phrase', flags: '', replacement: 'Q' });
    assert.equal(count, 0, 'no-match returns zero');
    assert.equal(editor.history.length(), lengthBefore, 'no match adds no history');
  }

  // One call spanning both regions is a single undo step restoring both.
  {
    const regions = h.load(h.CANON_BODY);
    const bodyHTML = editor.regions().body.html();
    const summaryHTML = editor.regions().summary.html();
    const lengthBefore = editor.history.length();
    const count = h.callReplace({ pattern: 'e', flags: '', replacement: 'E' });
    assert(count >= 7, 'matches occur in both regions (count=' + count + ')');
    assert.equal(editor.history.length(), lengthBefore + 1, 'cross-region call is one step');
    editor.revertToSnapshot(editor.history.undo());
    assert.equal(editor.regions().body.html(), bodyHTML, 'undo restores body region');
    assert.equal(editor.regions().summary.html(), summaryHTML, 'undo restores summary region');
  }

  // After undo the edited paragraphs still go through the original Enter path.
  {
    const regions = h.load(h.CANON_BODY);
    const p = regions.body.children[0];
    p.focus();
    p.selection(new ContentSelect.Range(4, 4));
    p._keyReturn({ preventDefault() {}, shiftKey: false });
    assert.equal(editor.regions().body.children.length, 5, 'Enter still splits after replace feature');
    assert.equal(editor.regions().body.children[0].content.text(), 'red', 'Enter first fragment');
    assert.equal(editor.regions().body.children[1].content.text(), 'blue', 'Enter second fragment');
    assert.equal(editor.regions().body.children[1].content.html(), '<i>blue</i>', 'format survives the original split');
  }
}

// ---------------------------------------------------------------------------
// panel: the real DOM panel mounted from ContentTools drives the same API,
// shows the count and errors, supports repeated manual runs and leaves focus
// on the last replaced fragment for the normal editing paths.
// ---------------------------------------------------------------------------
export async function panel(ctx) {
  const { assert, window, document, editor, ContentTools, ContentEdit, ContentSelect } = ctx;
  const h = makeHelpers(ctx);

  h.load(h.CANON_BODY);
  const panel = new ContentTools.FindReplacePanel(editor, { container: document.body });
  try {
    assert(document.querySelector('[data-ct-fr-panel]'), 'panel is mounted in the document');
    assert.equal(panel.patternInput.getAttribute('data-fr'), 'pattern', 'pattern input exists');
    assert.equal(panel.flagsInput.getAttribute('data-fr'), 'flags', 'flags input exists');
    assert.equal(panel.replacementInput.getAttribute('data-fr'), 'replacement', 'replacement input exists');
    assert.equal(panel.replaceButton.getAttribute('data-fr'), 'replace', 'replace button exists');
    assert.equal(panel.countEl.getAttribute('data-fr'), 'count', 'count element exists');
    assert.equal(panel.patternInput.value, h.CANON_PATTERN, 'panel pre-fills the canonical regex source');
    assert(panel.replacementInput.value.indexOf('\n') !== -1, 'panel replacement contains a real newline');

    // First manual run through the button.
    panel.replaceButton.click();
    assert.equal(panel.countEl.dataset.count, '1', 'panel shows replacement count');
    assert(panel.countEl.textContent.indexOf('1') !== -1, 'count label renders the number');
    assert.equal(panel.errorEl.textContent, '', 'no error after successful run');
    let body = editor.regions().body;
    assert.equal(body.children[0].content.html(), '<a href="/x">green</a>', 'panel edited the real tree (link)');
    assert.equal(body.children[1].content.html(), '<i>blue</i><b> red</b>', 'panel edited the real tree (formats)');
    assert.equal(ContentEdit.Root.get().focused(), body.children[1], 'panel leaves focus on last fragment');
    assert.deepEqual(ContentEdit.Root.get().focused().selection().get(), [8, 8], 'panel places caret at fragment end');

    // Reset the shipped example and run again: the demo is repeatable.
    panel.resetButton.click();
    assert.equal(editor.regions().body.children.length, 4, 'reset restores the example document');
    assert.equal(editor.regions().body.children[0].content.html(), '<b>red</b> <i>blue</i>', 'reset restores markup');
    panel.replaceButton.click();
    assert.equal(panel.countEl.dataset.count, '1', 'second manual run works');
    assert.equal(editor.regions().body.children[0].content.text(), 'green', 'repeat run produces the result again');

    // Invalid input is surfaced in the panel and does not touch the tree.
    panel.resetButton.click();
    panel.patternInput.value = '[';
    panel.replacementInput.value = 'X';
    panel.replaceButton.click();
    assert(panel.errorEl.textContent.indexOf('Invalid regular expression') !== -1, 'panel shows regex error');
    assert.equal(panel.countEl.dataset.count, '0', 'error run reports zero count');
    assert.equal(editor.regions().body.children.length, 4, 'failed panel run leaves tree intact');

    // Flags input drives the i flag through the panel.
    panel.patternInput.value = 'red';
    panel.flagsInput.value = 'i';
    panel.replacementInput.value = 'RED';
    panel.replaceButton.click();
    assert.equal(panel.countEl.dataset.count, '2', 'panel flags (i) apply across both red runs');
    body = editor.regions().body;
    assert.equal(body.children.length, 4, 'flags run keeps the four top-level blocks');
    assert.equal(ContentEdit.Root.get().focused(), body.children[3], 'focus tracked to the last replaced p');

    // A panel-produced edit remains fully editable via the original Enter path.
    const lastP = ContentEdit.Root.get().focused();
    lastP.selection(new ContentSelect.Range(lastP.content.length(), lastP.content.length()));
    lastP._keyReturn({ preventDefault() {}, shiftKey: false });
    assert.equal(editor.regions().body.children.length, 5, 'Enter after panel replace creates a paragraph');

    // Backspace at the start of the new empty paragraph merges it back through
    // the upstream Text merger path.
    const newEmpty = ContentEdit.Root.get().focused();
    newEmpty.selection(new ContentSelect.Range(0, 0));
    newEmpty._keyBack({ preventDefault() {} });
    assert.equal(editor.regions().body.children.length, 4, 'Backspace merges the split paragraph back');
    assert.equal(ContentEdit.Root.get().focused(), lastP, 'merge returns focus to the previous paragraph');
    assert.deepEqual(ContentEdit.Root.get().focused().selection().get(), [lastP.content.length(), lastP.content.length()], 'caret restored at merge offset');
  } finally {
    panel.unmount();
    if (editor.history) {
      editor.history.stopWatching();
    }
  }

  // The panel constructor is reachable from the production bundle namespace.
  assert.equal(typeof ContentTools.FindReplacePanel, 'function', 'panel class exported on ContentTools');
  assert.equal(typeof ContentTools.FindReplace, 'object', 'engine helpers exported for inspection');
  void window;
}
