'use strict';
/*
 * Regression suite for the scoped media-context override view.
 *
 * Entry point required by task_support/run-target.cjs:
 *   module.exports = { async run(check) { ... } }
 * `check(condition, message)` is the runner's real assertion hook (it counts
 * calls and throws on failure).
 *
 * The DOM sections render the SHIPPED lib build with the vendored React 16
 * bundles inside a real jsdom document and drive actual DOM events
 * (click / native-value + input / blur), so the controlled round-trip, the
 * uncontrolled continuous flow and the view switching all exercise the real
 * component interaction path. The pure model/surgery sections assert the
 * cascade/positional/ownership semantics directly against lib/utils/scoped.
 */

const path = require('node:path');
const assert = require('node:assert/strict');
const { JSDOM } = require('jsdom');

// ---------------------------------------------------------------------------
// Supply the DOM/CSSOM the shipped UI needs (must exist before requiring the
// CommonJS UI loader, because lib/utils/stylize touches document at load).
// ---------------------------------------------------------------------------
const dom = new JSDOM('<!doctype html><html><head></head><body></body></html>', {
  url: 'http://localhost/style-workbench/',
  pretendToBeVisual: true
});
const win = dom.window;
const doc = win.document;

function defineGlobal(name, value) {
  try {
    Object.defineProperty(globalThis, name, { value, configurable: true, writable: true });
  } catch (err) {
    try { globalThis[name] = value; } catch (_) { /* read-only built-in (e.g. navigator) */ }
  }
}
defineGlobal('window', win);
defineGlobal('document', doc);
defineGlobal('navigator', win.navigator);
defineGlobal('HTMLElement', win.HTMLElement);
defineGlobal('Element', win.Element);
defineGlobal('Node', win.Node);
defineGlobal('Event', win.Event);
defineGlobal('MouseEvent', win.MouseEvent);
defineGlobal('FocusEvent', win.FocusEvent);
defineGlobal('KeyboardEvent', win.KeyboardEvent);
if (win.MessageChannel) defineGlobal('MessageChannel', win.MessageChannel);
if (win.requestAnimationFrame) globalThis.requestAnimationFrame = win.requestAnimationFrame.bind(win);
if (win.cancelAnimationFrame) globalThis.cancelAnimationFrame = win.cancelAnimationFrame.bind(win);

const REPO = path.resolve(__dirname, '..');
const { load } = require(path.join(REPO, 'task_support', 'load-ui.cjs'));
const React = require(path.join(REPO, 'vendor', 'react', 'react.js'));
const ReactDOM = load('vendor/react-dom/react-dom.js');
const StyleEditor = load('lib/index.js').default;
const scopedApi = load('lib/index.js').scoped;

const parse = require(path.join(REPO, 'lib', 'utils', 'parse')).default;
const identify = require(path.join(REPO, 'lib', 'utils', 'identify')).default;
const S = require(path.join(REPO, 'lib', 'utils', 'scoped'));

const tick = (ms) => new Promise((resolve) => setTimeout(resolve, ms == null ? 0 : ms));

function $(selector, root) { return (root || doc).querySelector(selector); }
function $$(selector, root) { return Array.from((root || doc).querySelectorAll(selector)); }

function rowByKey(container, key) {
  return $$('[data-testid="scope-row"]', container).find((r) => r.getAttribute('data-key') === key) || null;
}

function clickEl(el) {
  if (!el) throw new Error('clickEl: element missing');
  el.dispatchEvent(new win.MouseEvent('click', { bubbles: true, cancelable: true }));
}

// React's value tracker wraps the prototype value setter; assign through the
// original prototype setter so React observes the change and fires onChange.
function setNativeValue(el, value) {
  if (!el) throw new Error('setNativeValue: element missing');
  const proto = el.tagName === 'TEXTAREA' ? win.HTMLTextAreaElement.prototype : win.HTMLInputElement.prototype;
  const descriptor = Object.getOwnPropertyDescriptor(proto, 'value');
  descriptor.set.call(el, String(value));
  el.dispatchEvent(new win.Event('input', { bubbles: true }));
}

function blurEl(el) {
  if (!el) throw new Error('blurEl: element missing');
  el.dispatchEvent(new win.FocusEvent('blur', { bubbles: false, cancelable: true }));
}

function mount(element) {
  const container = doc.createElement('div');
  doc.body.appendChild(container);
  ReactDOM.render(element, container);
  return {
    container,
    unmount() {
      ReactDOM.unmountComponentAtNode(container);
      if (container.parentNode) container.parentNode.removeChild(container);
    }
  };
}

// Controlled harness that echoes every preserved output back as `value`, like
// a real controlled parent store.
class ControlledHarness extends React.Component {
  constructor(props) {
    super(props);
    this.state = { css: props.initialCss };
    this.events = [];
  }
  handleChange = (out) => {
    this.events.push(out);
    this.setState({ css: out });
  };
  replace(css) { this.setState({ css }); }
  render() {
    return React.createElement(StyleEditor, {
      value: this.state.css,
      scope: this.props.scope,
      outputFormats: 'preserved',
      onChange: this.handleChange
    });
  }
}

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

// Comprehensive semantic fixture: duplicate/fallback declarations, a string
// containing braces/semicolons, case-sensitive custom properties, two
// same-condition media siblings, a two-level media path and a file-end root
// !important rule that must beat branch normal values.
const FIXTURE = [
  '/* top author comment */',
  '.card {',
  '  color: red;',
  '  color: blue;',
  '  padding: 0;',
  '  padding: 0 10px;',
  '  --Tone: "a;b}";',
  '  content: "x}@media {";',
  '}',
  '@media screen {',
  '  .card { color: green; }',
  '}',
  '@media screen {',
  '  .card { color: purple; }',
  '  @media (min-width: 1px) {',
  '    .card { padding: 2px; color: olive; }',
  '  }',
  '}',
  '.card {',
  '  --tone: "b";',
  '  color: black !important;',
  '}',
  ''
].join('\n');

// CRLF + comments + @import + @supports (must NOT count as a media ancestor)
// plus an unrecognized brace at-rule.
const CRLF_FIXTURE = [
  '/* crlf author comment */',
  '@import "theme.css";',
  '@supports (display: grid) {',
  '  .card { color: teal; }',
  '}',
  '@unknown-thing foo { .widget { color: red; } }',
  '@media screen {',
  '  .card { color: red; }',
  '}'
].join('\r\n') + '\r\n';

const UI_C1 = '.card { color: red; }\n@media screen { .card { color: green; } }\n@media screen { .card { color: purple; } }\n.card { color: black !important; }\n';
const UI_C2 = '@media screen {\n  .card { color: red; }\n}\n@media screen {\n  .card { color: blue; }\n  @media (min-width: 1px) { .card { padding: 1px; } }\n}\n';
const UI_C5 = '@media screen { .card { color: teal; } }\n';

const S0 = { selector: '.card', mediaPath: [0] };
const S1 = { selector: '.card', mediaPath: [1] };
const S10 = { selector: '.card', mediaPath: [1, 0] };

// ---------------------------------------------------------------------------
// run(check)
// ---------------------------------------------------------------------------

async function run(check) {
  const ok = (condition, message) => check(Boolean(condition), message || 'expected condition');
  const eq = (actual, expected, message) => {
    try {
      assert.deepStrictEqual(actual, expected);
      check(true, message || 'deep equal');
    } catch (err) {
      check(false, (message || 'deep equal') + ' :: ' + err.message);
    }
  };

  // ===========================================================================
  // 1. Pure semantics: property keys, positional media location, merge model
  // ===========================================================================

  ok(typeof scopedApi.applyScopeUpsert === 'function', 'package entry exposes scoped API');
  ok(typeof StyleEditor === 'function', 'package default export is the StyleEditor component');

  eq(S.propertyKey('COLOR'), 'color', 'ordinary property lower-cased (ASCII)');
  eq(S.propertyKey('  Color '), 'color', 'property key trims whitespace');
  eq(S.propertyKey('--Tone'), '--Tone', 'custom property keeps case');
  eq(S.propertyKey('--tone'), '--tone', 'custom property --tone is its own key');
  ok(S.propertyKey('--Tone') !== S.propertyKey('--tone'), 'custom property case distinguishes keys');

  const tree = parse(FIXTURE);
  identify(tree);
  const branches = S.flattenBranches(S.branchTree(tree, []));
  eq(branches.map((b) => b.path), [[0], [1], [1, 0]], 'mediaPath positions: two same-condition siblings + nested block');
  eq(branches[0].condition, '@media screen', 'first branch condition text');
  eq(branches[1].condition, '@media screen', 'second same-condition block keeps its own position');
  ok(branches[0].path[0] !== branches[1].path[0], 'identical condition text = two distinct positions');

  const model0 = S.buildScopeModel(tree, S0, null);
  ok(model0.ok, 'model path [0] resolves');
  const color0 = model0.rows.find((r) => r.key === 'color');
  ok(color0, 'path [0] has color row');
  eq(color0.effective.value, 'black', 'path [0] effective color from file-end root important');
  eq(color0.effective.important, true, 'effective color is important');
  eq(color0.effective.source.mediaPath, [], 'winner source is root mediaPath []');
  eq(color0.effective.source.ruleIndex, 1, 'winner is root complete rule #1');
  eq(color0.sources.length, 4, 'all duplicate color declarations retained (red, blue, green, black)');
  ok(color0.sources.some((s) => s.rawValue.includes('red')), 'duplicate red raw retained');
  ok(color0.sources.some((s) => s.rawValue.includes('blue')), 'duplicate blue raw retained (fallback)');
  ok(color0.sources.some((s) => s.rawValue.includes('green') && s.mediaPath.length === 1 && s.mediaPath[0] === 0), 'branch [0] green source attributed');
  ok(color0.sources.some((s) => s.rawValue.includes('black') && s.important), 'root black !important source retained');

  const padding0 = model0.rows.find((r) => r.key === 'padding');
  eq(padding0.effective.value, '0 10px', 'fallback pair: later declaration wins');
  eq(padding0.sources.length, 2, 'both fallback declarations kept');
  ok(padding0.sources[0].rawValue.includes('0') && !padding0.sources[0].rawValue.includes('10px'), 'first fallback raw preserved');

  const toneA = model0.rows.find((r) => r.key === '--Tone');
  const toneB = model0.rows.find((r) => r.key === '--tone');
  ok(toneA && toneB, 'both custom-property casings are separate rows');
  ok(toneA.effective.value.includes('a;b}'), 'custom property string with braces/semicolons survives');
  eq(toneB.effective.value, '"b"', 'lower-case --tone value independent');

  const model1 = S.buildScopeModel(tree, S1, null);
  const color1 = model1.rows.find((r) => r.key === 'color');
  ok(color1.sources.some((s) => s.mediaPath.join(',') === '1' && s.rawValue.includes('purple')), 'path [1] sees its own purple');
  ok(!color1.sources.some((s) => s.mediaPath.join(',') === '0'), 'other media sibling [0] excluded');
  ok(!color1.sources.some((s) => s.mediaPath.join(',') === '1,0'), 'deeper branch [1,0] excluded from path [1]');

  const model10 = S.buildScopeModel(tree, S10, null);
  ok(model10.ok, 'two-level path [1,0] resolves');
  const color10 = model10.rows.find((r) => r.key === 'color');
  ok(color10.sources.some((s) => s.mediaPath.join(',') === '1' && s.rawValue.includes('purple')), 'two-level context inherits outer media [1]');
  ok(color10.sources.some((s) => s.mediaPath.join(',') === '1,0' && s.rawValue.includes('olive')), 'two-level context sees target olive');
  eq(color10.effective.value, 'black', 'file-end root important beats two levels of branch normal values');
  eq(color10.effective.source.mediaPath, [], 'cascade winner still root');
  const padding10 = model10.rows.find((r) => r.key === 'padding');
  eq(padding10.effective.value, '2px', 'nested target padding wins within context');
  eq(padding10.effective.source.mediaPath, [1, 0], 'nested source mediaPath [1,0]');
  eq(padding10.effective.source.ruleIndex, 0, 'nested rule ordinal #0 in its container');

  const bad2 = S.buildScopeModel(tree, { selector: '.card', mediaPath: [2] }, null);
  ok(!bad2.ok && /定位失败|不存在/.test(bad2.error), 'missing sibling index [2] is a location error');
  const bad00 = S.buildScopeModel(tree, { selector: '.card', mediaPath: [0, 0] }, null);
  ok(!bad00.ok, 'path [0,0] missing nested media is an error (no root fallback)');
  const badWrite = S.applyScopeUpsert(FIXTURE, { selector: '.card', mediaPath: [2] }, { name: 'x', value: 'y' });
  ok(badWrite.ok === false, 'write refused on nonexistent path');
  const badRemove = S.applyScopeRemove(FIXTURE, { selector: '.card', mediaPath: [9] }, 'color');
  ok(badRemove.ok === true && badRemove.css === FIXTURE, 'remove on bad path is a no-op, not a root edit');

  // CRLF / comments / @import / @supports / unknown at-rule preservation + indexing
  const crlfTree = parse(CRLF_FIXTURE);
  identify(crlfTree);
  const crlfBranches = S.flattenBranches(S.branchTree(crlfTree, []));
  eq(crlfBranches.map((b) => b.path), [[0]], '@supports is not a media ancestor; only the @media is position 0');
  const crlfModel = S.buildScopeModel(crlfTree, { selector: '.card', mediaPath: [0] }, null);
  const crlfColor = crlfModel.rows.find((r) => r.key === 'color');
  eq(crlfColor.effective.value, 'red', 'CRLF fixture path [0] inherits the @media red');
  eq(crlfColor.effective.source.mediaPath, [0], 'source attributed to the real @media despite @supports before it');

  // ===========================================================================
  // 2. Text surgery: canonical block, one rule per context, exact restore,
  //    sibling isolation, untouched fragments
  // ===========================================================================

  let up = S.applyScopeUpsert(FIXTURE, S0, { name: 'color', value: 'black', important: true });
  ok(up.ok, 'upsert [0] ok');
  ok(up.css.includes('\n.card {\n  color: black !important;\n}\n'), 'canonical important block format');
  const firstMediaAt = up.css.indexOf('@media screen');
  const owned0 = S.findOwnedBlock(up.css, S0);
  ok(owned0 && owned0.t0 > firstMediaAt, 'owned block lives inside the first @media context');
  ok(up.css.includes('/* top author comment */'), 'author comment preserved');
  ok(up.css.includes('content: "x}@media {";'), 'string with braces preserved verbatim');
  ok(up.css.includes('--Tone: "a;b}";'), 'custom property string preserved');

  // Same-condition siblings are independent positions.
  let sibA = S.applyScopeUpsert(FIXTURE, S0, { name: 'color', value: 'one' });
  let sibB = S.applyScopeUpsert(sibA.css, S1, { name: 'color', value: 'two' });
  const obA = S.findOwnedBlock(sibB.css, S0);
  const obB = S.findOwnedBlock(sibB.css, S1);
  eq(obA.decls[0].value, 'one', 'sibling [0] owns value one');
  eq(obB.decls[0].value, 'two', 'same-condition sibling [1] owns value two');
  const secondMediaAt = sibB.css.indexOf('@media screen', firstMediaAt + 1);
  ok(obB.t0 > secondMediaAt, 'sibling [1] block is in the second @media');
  const afterRemoveA = S.applyScopeRemove(sibB.css, S0, 'color');
  ok(afterRemoveA.css.includes('color: two'), 'removing [0] does not touch [1] override');
  ok(!S.findOwnedBlock(afterRemoveA.css, S0), '[0] rule removed entirely');

  // Two-level insertion lands in the nested container.
  const up10 = S.applyScopeUpsert(FIXTURE, S10, { name: 'width', value: '7px' });
  ok(up10.ok, 'two-level upsert ok');
  ok(up10.css.includes('\n.card {\n  width: 7px;\n}\n'), 'two-level canonical block');
  const ob10 = S.findOwnedBlock(up10.css, S10);
  const nestedFrame = S.locateContextFrame(up10.css, S10).frame;
  ok(ob10 && ob10.t0 > nestedFrame.open && ob10.t1 <= nestedFrame.close + 1, 'nested override inserted before the nested media block close');

  // Update same property in place; add a second property into the SAME rule.
  let seq = S.applyScopeUpsert(FIXTURE, S0, { name: 'color', value: 'red' });
  seq = S.applyScopeUpsert(seq.css, S0, { name: 'color', value: 'navy', important: true });
  let block = S.findOwnedBlock(seq.css, S0);
  eq(block.decls.length, 1, 'updating a property keeps one declaration');
  eq(block.decls[0], { key: 'color', name: 'color', value: 'navy', important: true }, 'updated declaration content/flag');
  seq = S.applyScopeUpsert(seq.css, S0, { name: 'width', value: '12px' });
  block = S.findOwnedBlock(seq.css, S0);
  eq(block.decls.map((d) => d.key), ['color', 'width'], 'second property joins the same owned rule');
  // Exactly one canonical owned block for the context.
  const located = S.locateContextFrame(seq.css, S0.mediaPath);
  const matching = located.frame.children.filter((b) => b.complete && String(b.prelude || '').trim() === '.card');
  eq(matching.length, 2, 'context contains the author .card rule plus the single editor rule');

  let rmColor = S.applyScopeRemove(seq.css, S0, 'color');
  block = S.findOwnedBlock(rmColor.css, S0);
  eq(block.decls.map((d) => d.key), ['width'], 'withdraw one property removes only that declaration');
  let rmAll = S.applyScopeRemove(rmColor.css, S0, 'width');
  eq(rmAll.css, FIXTURE, 'withdrawing the last override restores the input byte-for-byte');

  // Root context appends at EOF and restores exactly. A first creation has no
  // ledger yet (knownDecls=null), so a canonically-formatted author rule at EOF
  // must never be adopted as the editor's block.
  let rootUp = S.applyScopeUpsert(FIXTURE, { selector: '.card', mediaPath: [] }, { name: 'color', value: 'blue', important: true }, null);
  ok(rootUp.ok, 'root upsert ok');
  ok(rootUp.css.endsWith('\n.card {\n  color: blue !important;\n}\n'), 'root override appended at file end in canonical format');
  ok(rootUp.css.includes('--tone: "b";'), 'canonical-looking author root rule left untouched');
  let rootRm = S.applyScopeRemove(rootUp.css, { selector: '.card', mediaPath: [] }, 'color', rootUp.decls);
  eq(rootRm.css, FIXTURE, 'root last-override withdrawal restores verbatim');

  // CRLF fixture: create then withdraw must restore every CRLF byte and keep
  // @import / @supports / unknown at-rule / comment untouched throughout.
  let crlfUp = S.applyScopeUpsert(CRLF_FIXTURE, { selector: '.card', mediaPath: [0] }, { name: 'color', value: 'blue' });
  ok(crlfUp.ok, 'CRLF upsert ok');
  ok(crlfUp.css.includes('/* crlf author comment */'), 'CRLF comment kept');
  ok(crlfUp.css.includes('@import "theme.css";'), '@import left as-is (not expanded)');
  ok(crlfUp.css.includes('@supports (display: grid)'), '@supports fragment kept');
  ok(crlfUp.css.includes('@unknown-thing foo { .widget { color: red; } }'), 'unrecognized at-rule kept');
  ok(crlfUp.css.includes('\r\n'), 'CRLF line endings on author fragments preserved');
  const crlfRm = S.applyScopeRemove(crlfUp.css, { selector: '.card', mediaPath: [0] }, 'color', crlfUp.decls);
  eq(crlfRm.css, CRLF_FIXTURE, 'CRLF source restored byte-for-byte after last withdrawal');

  // ===========================================================================
  // 3. Real component events — controlled echo, ownership continuity
  // ===========================================================================

  const harnessRef = React.createRef();
  const controlled = mount(React.createElement(ControlledHarness, { ref: harnessRef, initialCss: UI_C1, scope: S0 }));
  const cc = controlled.container;
  await tick();

  ok($('[data-testid="scoped-view"]', cc), 'UI: scoped view renders when scope prop is given');
  ok(!$('[data-testid="scope-locate-error"]', cc), 'UI: controlled [0] locates without error');
  ok($('[data-testid="scope-context-line"]', cc).textContent.includes('mediaPath [0]'), 'UI: context line shows [0]');

  let cRow = rowByKey(cc, 'color');
  ok(cRow, 'UI: color row rendered');
  ok(cRow.querySelector('[data-testid="effective-value"]').textContent.includes('black'), 'UI: effective black shown');
  ok(cRow.querySelector('[data-testid="effective-source"]').textContent.includes('规则 #1'), 'UI: source rule index shown');
  const sourceEntries = $$('[data-testid="source-entry"]', cRow).map((e) => e.textContent);
  ok(sourceEntries.length >= 3, 'UI: every source declaration rendered (red/green/black retained)');
  ok(sourceEntries.join('|').includes('red') && sourceEntries.join('|').includes('green') && sourceEntries.join('|').includes('black'), 'UI: source list keeps all branch/root declarations');

  // Click "局部覆盖" — copies effective value + important flag through a real event.
  clickEl(cRow.querySelector('[data-testid="create-override"]'));
  await tick();
  const harness = harnessRef.current;
  ok(harness.events.length === 1, 'UI controlled: one onChange per create click');
  const outCreate = harness.events[0];
  ok(typeof outCreate === 'string', 'UI controlled: preserved callback emits source string');
  ok(outCreate.includes('\n.card {\n  color: black !important;\n}\n'), 'UI controlled: copied effective value+important into canonical rule');
  eq(harness.state.css, outCreate, 'UI controlled: parent echoed the output as value');

  // The echo must preserve editor ownership (withdraw still available).
  cRow = rowByKey(cc, 'color');
  ok(cRow.querySelector('[data-testid="remove-override"]'), 'UI controlled: ownership continues after value echo');
  eq(cRow.querySelector('[data-testid="local-value"]').value, 'black', 'UI: local input seeded with copied effective value');
  ok(cRow.querySelector('[data-testid="local-important"]').checked === true, 'UI: important checkbox copied as checked');
  ok(cRow.querySelector('[data-testid="local-superseded"]'), 'UI: suppression by later root important is visible with source');

  // Edit the local value through the real input event + blur path.
  const localInput = cRow.querySelector('[data-testid="local-value"]');
  setNativeValue(localInput, 'navy');
  await tick();
  blurEl(localInput);
  await tick();
  const outEdit = harness.events[harness.events.length - 1];
  eq(S.readOwnedDecls(outEdit, S0)[0], { key: 'color', name: 'color', value: 'navy', important: true }, 'UI controlled: blur updates the same owned declaration');

  // Toggle important via a real checkbox click.
  const impBox = cRow.querySelector('[data-testid="local-important"]');
  clickEl(impBox);
  await tick();
  const outImp = harness.events[harness.events.length - 1];
  const ownedAfterImp = S.readOwnedDecls(outImp, S0);
  eq(ownedAfterImp[0].important, false, 'UI controlled: important flag toggled off');
  ok(outImp.includes('\n.card {\n  color: navy;\n}\n'), 'UI controlled: normal decl canonical format after toggle');

  // Add a brand-new property via the add form events.
  setNativeValue($('[data-testid="add-property-name"]', cc), 'width');
  setNativeValue($('[data-testid="add-property-value"]', cc), '10px');
  await tick();
  clickEl($('[data-testid="add-property-submit"]', cc));
  await tick();
  const outAdd = harness.events[harness.events.length - 1];
  eq(S.readOwnedDecls(outAdd, S0).map((d) => d.key), ['color', 'width'], 'UI controlled: added property joins the one owned rule');

  // Withdraw color, then width — final echoed output must be verbatim input.
  cRow = rowByKey(cc, 'color');
  clickEl(cRow.querySelector('[data-testid="remove-override"]'));
  await tick();
  const outRmColor = harness.events[harness.events.length - 1];
  eq(S.readOwnedDecls(outRmColor, S0).map((d) => d.key), ['width'], 'UI controlled: withdraw color leaves width');

  const wRow = rowByKey(cc, 'width');
  ok(wRow && wRow.querySelector('[data-testid="remove-override"]'), 'UI controlled: width row offers withdraw');
  clickEl(wRow.querySelector('[data-testid="remove-override"]'));
  await tick();
  const outFinal = harness.events[harness.events.length - 1];
  eq(outFinal, UI_C1, 'UI controlled: full withdrawal restores the original source through echo');
  ok(!$('[data-testid="remove-override"]', cc), 'UI controlled: no editor withdraw controls remain');
  controlled.unmount();

  // preserved / machine / pretty are generated from the SAME scope result.
  const multiEvents = [];
  const multi = mount(React.createElement(StyleEditor, {
    defaultValue: UI_C1,
    outputFormats: 'preserved,machine,pretty',
    scope: S0,
    onChange: (value) => multiEvents.push(value)
  }));
  const mc = multi.container;
  await tick();
  clickEl(rowByKey(mc, 'color').querySelector('[data-testid="create-override"]'));
  await tick();
  ok(multiEvents.length === 1 && Array.isArray(multiEvents[0]), 'UI: multi-format onChange delivers one output array');
  const formats = multiEvents[0] || [];
  eq(formats.length, 3, 'UI: three formats requested');
  ok(typeof formats[0] === 'string' && formats[0].includes('\n.card {\n  color: black !important;\n}\n'), 'UI: preserved format is the edited source');
  ok(Array.isArray(formats[1]) && formats[1].length > 0 && formats[1][0] && formats[1][0].type, 'UI: machine format is the rule tree');
  ok(typeof formats[2] === 'string' && formats[2].includes('.card') && formats[2].includes('color'), 'UI: pretty format generated from the same result');
  multi.unmount();

  // ===========================================================================
  // 4. Real component events — uncontrolled (defaultValue) continuous flow,
  //    branch switching persistence and the two-view switch + tree editing
  // ===========================================================================

  const uEvents = [];
  const uncontrolled = mount(React.createElement(StyleEditor, {
    defaultValue: UI_C2,
    outputFormats: 'preserved',
    scope: S1,
    onChange: (out) => uEvents.push(out)
  }));
  const uc = uncontrolled.container;
  await tick();

  ok($('[data-testid="scoped-view"]', uc), 'UI uncontrolled: scope view from defaultValue');
  ok($('[data-testid="scope-context-line"]', uc).textContent.includes('[1]'), 'UI uncontrolled: starts at prop mediaPath [1]');
  let uColor = rowByKey(uc, 'color');
  ok(uColor.querySelector('[data-testid="effective-value"]').textContent.includes('blue'), 'UI uncontrolled: [1] effective blue');
  ok(uColor.querySelector('[data-testid="effective-source"]').textContent.includes('1 · 规则 #0'), 'UI uncontrolled: source tagged mediaPath [1] rule #0');

  clickEl(uColor.querySelector('[data-testid="create-override"]'));
  await tick();
  ok(uEvents.length === 1, 'UI uncontrolled: create emits onChange');
  eq(S.readOwnedDecls(uEvents[0], S1)[0], { key: 'color', name: 'color', value: 'blue', important: false }, 'UI uncontrolled: override seeds blue normal');

  // Switch branches on the page; ownership of [1] must stay put.
  clickEl($('[data-testid="branch-0"]', uc));
  await tick();
  ok($('[data-testid="scope-context-line"]', uc).textContent.includes('[0]'), 'UI: branch switch to [0]');
  const row0 = rowByKey(uc, 'color');
  ok(row0 && row0.querySelector('[data-testid="create-override"]'), 'UI: branch [0] has no [1] ownership leaked');
  ok(!row0.querySelector('[data-testid="remove-override"]'), 'UI: [0] shows no withdraw');

  clickEl($('[data-testid="branch-1-0"]', uc));
  await tick();
  ok($('[data-testid="scope-context-line"]', uc).textContent.includes('[1, 0]'), 'UI: branch switch to two-level [1,0]');
  ok(rowByKey(uc, 'padding'), 'UI: nested branch shows padding row');
  ok(!rowByKey(uc, 'color').querySelector('[data-testid="remove-override"]'), 'UI: nested branch has no ownership');

  clickEl($('[data-testid="branch-1"]', uc));
  await tick();
  ok($('[data-testid="scope-context-line"]', uc).textContent.includes('[1]'), 'UI: switch back to [1]');
  uColor = rowByKey(uc, 'color');
  ok(uColor.querySelector('[data-testid="remove-override"]'), 'UI: override ownership survives branch round-trip');
  eq(uColor.querySelector('[data-testid="local-value"]').value, 'blue', 'UI: local value unchanged after branch switches');

  // Continuous uncontrolled edits.
  const uLocal = uColor.querySelector('[data-testid="local-value"]');
  setNativeValue(uLocal, 'cyan');
  await tick();
  blurEl(uLocal);
  await tick();
  eq(S.readOwnedDecls(uEvents[uEvents.length - 1], S1)[0].value, 'cyan', 'UI uncontrolled: continuous value edit works');

  setNativeValue($('[data-testid="add-property-name"]', uc), 'margin');
  setNativeValue($('[data-testid="add-property-value"]', uc), '3px');
  await tick();
  clickEl($('[data-testid="add-property-submit"]', uc));
  await tick();
  eq(S.readOwnedDecls(uEvents[uEvents.length - 1], S1).map((d) => d.key), ['color', 'margin'], 'UI uncontrolled: second property added continuously');

  uColor = rowByKey(uc, 'color');
  clickEl(uColor.querySelector('[data-testid="remove-override"]'));
  await tick();
  eq(S.readOwnedDecls(uEvents[uEvents.length - 1], S1).map((d) => d.key), ['margin'], 'UI uncontrolled: color withdrawn, margin remains');

  // Switch to the original rule-tree view; the real Rule/Declaration interaction
  // must still work and coexist with the owned rule.
  clickEl($('[data-testid="view-tree"]', uc));
  await tick();
  ok(!$('[data-testid="scoped-view"]', uc), 'UI: tree view replaces panel');
  ok($('[data-testid="view-tree"]', uc) && $('[data-testid="view-scope"]', uc), 'UI: view switch controls remain');
  ok(uc.textContent.includes('@media (min-width: 1px)'), 'UI tree: nested media still rendered');
  ok(uc.textContent.includes('margin'), 'UI tree: editor-owned rule visible in the tree');

  const blueSpan = $$('span', uc).find((s) => s.textContent === 'blue');
  ok(blueSpan, 'UI tree: author blue declaration value present');
  clickEl(blueSpan);
  await tick();
  const treeArea = uc.querySelector('textarea');
  ok(treeArea, 'UI tree: real Declaration editor opens on click');
  setNativeValue(treeArea, 'blue-tree');
  await tick();
  blurEl(treeArea);
  await tick();
  const treeEditedOutput = uEvents[uEvents.length - 1];
  ok(/color:\s*blue-tree/.test(treeEditedOutput), 'UI tree: direct Declaration edit flows through onChange');
  ok(treeEditedOutput.includes('margin: 3px;'), 'UI tree: scoped owned declaration survives the tree edit');
  ok(treeEditedOutput.includes('@media (min-width: 1px)'), 'UI tree: structure preserved by tree edit');

  // Switch back to the context panel (branch selection retained) and withdraw
  // the last override; the result must equal the core removal on the tree-edited source.
  clickEl($('[data-testid="view-scope"]', uc));
  await tick();
  ok($('[data-testid="scoped-view"]', uc), 'UI: scope view switches back');
  ok($('[data-testid="scope-context-line"]', uc).textContent.includes('[1]'), 'UI: branch path retained across view switches');
  const mRow = rowByKey(uc, 'margin');
  ok(mRow && mRow.querySelector('[data-testid="remove-override"]'), 'UI: margin override still owned after view round-trip');
  clickEl(mRow.querySelector('[data-testid="remove-override"]'));
  await tick();
  const uFinal = uEvents[uEvents.length - 1];
  const expectedAfterMarginRemove = S.applyScopeRemove(treeEditedOutput, S1, 'margin').css;
  eq(uFinal, expectedAfterMarginRemove, 'UI uncontrolled: final withdraw removes only the editor block');
  ok(!uFinal.includes('margin: 3px;'), 'UI: owned margin block gone');
  ok(/color:\s*blue-tree/.test(uFinal), 'UI: author tree edit retained after withdrawal');
  uncontrolled.unmount();

  // ===========================================================================
  // 5. Nonexistent prop path: error + write lock + recovery via branch switch
  // ===========================================================================

  const badMount = mount(React.createElement(StyleEditor, {
    defaultValue: UI_C5,
    outputFormats: 'preserved',
    scope: { selector: '.card', mediaPath: [9] },
    onChange: () => {}
  }));
  const bc = badMount.container;
  await tick();
  const errorBox = $('[data-testid="scope-locate-error"]', bc);
  ok(errorBox && /定位错误|不存在/.test(errorBox.textContent), 'UI: invalid mediaPath shows locating error');
  ok(!$('[data-testid="scope-rows"]', bc), 'UI: rows hidden on location error');
  ok(!$('[data-testid="create-override"]', bc), 'UI: no create/write action on invalid path');
  ok(!$('[data-testid="add-property-submit"]', bc), 'UI: add-property form hidden on invalid path');
  ok($$('[data-testid^="branch-"]', bc).filter((b) => b.tagName === 'BUTTON').length >= 2, 'UI: branch switcher still offers valid positions');

  clickEl($('[data-testid="branch-0"]', bc));
  await tick();
  ok(!$('[data-testid="scope-locate-error"]', bc), 'UI: switching to a valid branch clears the error');
  const recoveredRow = rowByKey(bc, 'color');
  ok(recoveredRow && recoveredRow.querySelector('[data-testid="create-override"]'), 'UI: write access restored after re-location');
  badMount.unmount();

  // ===========================================================================
  // 6. External source replacement clears old ownership and re-locates
  // ===========================================================================

  const extRef = React.createRef();
  const ext = mount(React.createElement(ControlledHarness, {
    ref: extRef,
    initialCss: UI_C1,
    scope: S0
  }));
  const ec = ext.container;
  await tick();
  clickEl(rowByKey(ec, 'color').querySelector('[data-testid="create-override"]'));
  await tick();
  const extHarness = extRef.current;
  ok(S.readOwnedDecls(extHarness.events[0], S0)[0].value === 'black', 'External: first source gets black override');

  // Parent supplies completely different author source (not our echoed output).
  extHarness.replace(UI_C5);
  await tick();
  eq(extHarness.state.css, UI_C5, 'External: new source propagated');
  ok(!$('[data-testid="remove-override"]', ec), 'External: old override ownership cleared');
  const newColorRow = rowByKey(ec, 'color');
  ok(newColorRow && newColorRow.querySelector('[data-testid="create-override"]'), 'External: new source treated as author input');
  ok(newColorRow.querySelector('[data-testid="effective-value"]').textContent.includes('teal'), 'External: model re-located in new text');

  clickEl(newColorRow.querySelector('[data-testid="create-override"]'));
  await tick();
  const extOut = extHarness.events[extHarness.events.length - 1];
  eq(S.readOwnedDecls(extOut, S0)[0].value, 'teal', 'External: new override created against the new source');
  ok(extOut.includes('color: teal; }'), 'External: new author fragment preserved');
  ext.unmount();

  // -------------------------------------------------------------------------
  // Teardown
  // -------------------------------------------------------------------------
  doc.body.innerHTML = '';
  if (typeof win.close === 'function') win.close();

  // The run-target child delivers the completion IPC from its own .then() after
  // run resolves; exit promptly on the success path so the forked runner does
  // not wait on jsdom/React handles.
  if (process.send) {
    setTimeout(() => process.exit(0), 250);
  }
}

module.exports = { run };
