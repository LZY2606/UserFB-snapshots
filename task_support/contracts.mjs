// Contracts for htmx's atomic out-of-band (OOB) mode.
//
// Each case records node identity (=== comparisons against captured references), the
// number/order of executed response scripts, and the htmx event sequence. Assertions are
// real `node:assert/strict` calls supplied by run-contracts.mjs.
import { createPage, swapAtomic, swapClassic } from './dom-environment.mjs'

/** @param {{assert: any, check: (c: any, m?: string) => void}} api */
export default async function contracts ({ assert, check }) {
  // 1. normal batch: all three targets update in one commit, scripts run once in response
  //    order after the DOM is complete, and the event order is beforeSwap* -> script -> afterSwap.
  {
    const page = createPage('<div id="main"></div><div id="a">A0</div><div id="b">B0</div><div id="c">C0</div>')
    const { document, log } = page
    const a0 = document.getElementById('a')
    const b0 = document.getElementById('b')
    const c0 = document.getElementById('c')
    const response = [
      '<div id="a" hx-swap-oob="innerHTML:#a">A1<script>recordScript("a1")</script></div>',
      '<div hx-swap-oob="outerHTML:#b">B1<div class="nested"><script>recordScript("b1")</script></div></div>',
      '<div id="c" hx-swap-oob="innerHTML:#c">C1<script>recordScript("c1")</script></div>',
      '<p>ignored main content</p>'
    ].join('')
    swapAtomic(page, '#main', response)

    assert.strictEqual(a0, document.getElementById('a'), 'innerHTML keeps the #a node object')
    assert.strictEqual(c0, document.getElementById('c'), 'innerHTML keeps the #c node object')
    assert.strictEqual(document.getElementById('c').textContent.includes('C1'), true, '#c node object received new content')
    assert.notStrictEqual(b0, document.getElementById('b'), 'outerHTML replaces the #b node object')
    assert.deepStrictEqual(log.scripts, ['a1', 'b1', 'c1'], 'scripts execute once each, in response order')
    assert.strictEqual(document.getElementById('a').textContent.includes('A1'), true, '#a received new content')
    assert.strictEqual(document.getElementById('c').textContent.includes('C1'), true, '#c received new content')
    // Timeline: beforeSwap negotiation, then all three scripts, then afterSwap, then settle.
    const beforeSwaps = log.timeline.filter(entry => entry.startsWith('htmx:oobBeforeSwap'))
    assert.deepStrictEqual(
      beforeSwaps,
      ['htmx:oobBeforeSwap:a', 'htmx:oobBeforeSwap:b', 'htmx:oobBeforeSwap:c'],
      'all beforeSwap negotiations happen before any commit'
    )
    const firstScript = log.timeline.indexOf('script:a1')
    const lastScript = log.timeline.lastIndexOf('script:c1')
    const firstAfterSwap = log.timeline.findIndex(entry => entry.startsWith('htmx:oobAfterSwap'))
    const settleIndex = log.timeline.findIndex(entry => entry.startsWith('htmx:afterSettle'))
    assert.ok(firstScript > log.timeline.indexOf('htmx:oobBeforeSwap:c'), 'scripts run only after negotiation')
    assert.ok(lastScript < firstAfterSwap, 'every script finishes before the first afterSwap')
    assert.ok(settleIndex > firstAfterSwap, 'settle fires after afterSwap')
    assert.strictEqual(log.scripts.length, 3, 'all three response scripts ran exactly once')
    const afterSwapNames = log.events.filter(entry => entry.startsWith('htmx:oobAfterSwap'))
    assert.deepStrictEqual(
      afterSwapNames,
      ['htmx:oobAfterSwap:a', 'htmx:oobAfterSwap:b', 'htmx:oobAfterSwap:c'],
      'afterSwap fires for every batch element in response order'
    )
    check(log.events.includes('htmx:oobAtomicRejected') === false, 'no rejection for a valid batch')
  }

  // 2. the second target cancels its beforeSwap: the whole batch is refused, including the
  //    already-negotiated first target and every response script.
  {
    const page = createPage('<div id="main"></div><div id="a">A0</div><div id="b">B0</div><div id="c">C0</div>')
    const { document, log, window } = page
    const a0 = document.getElementById('a')
    const b0 = document.getElementById('b')
    const c0 = document.getElementById('c')
    const before = document.body.innerHTML
    document.body.addEventListener('htmx:oobBeforeSwap', event => {
      if (event.detail.target.id === 'b') event.preventDefault()
    })
    swapAtomic(page, '#main', [
      '<div id="a" hx-swap-oob="innerHTML:#a">A1<script>recordScript("a")</script></div>',
      '<div hx-swap-oob="outerHTML:#b">B1<script>recordScript("b")</script></div>',
      '<div id="c" hx-swap-oob="innerHTML:#c">C1<script>recordScript("c")</script></div>'
    ].join(''))

    assert.strictEqual(a0, document.getElementById('a'), '#a untouched')
    assert.strictEqual(b0, document.getElementById('b'), '#b untouched')
    assert.strictEqual(c0, document.getElementById('c'), '#c untouched')
    assert.strictEqual(document.body.innerHTML, before, 'DOM is byte-identical after cancellation')
    assert.deepStrictEqual(log.scripts, [], 'no script ran')
    check(log.events.includes('htmx:oobAtomicRejected'), 'rejection was reported')
    assert.strictEqual(window.document.activeElement, document.body, 'focus did not move')
  }

  // 3. the third operation targets a missing element: nothing before it may commit.
  {
    const page = createPage('<div id="main"></div><div id="a">A0</div><div id="b">B0</div>')
    const { document, log } = page
    const a0 = document.getElementById('a')
    const b0 = document.getElementById('b')
    const before = document.body.innerHTML
    swapAtomic(page, '#main', [
      '<div id="a" hx-swap-oob="innerHTML:#a">A1<script>recordScript("a")</script></div>',
      '<div hx-swap-oob="outerHTML:#b">B1<script>recordScript("b")</script></div>',
      '<div hx-swap-oob="innerHTML:#missing">M1<script>recordScript("m")</script></div>'
    ].join(''))

    assert.strictEqual(a0, document.getElementById('a'), '#a untouched')
    assert.strictEqual(b0, document.getElementById('b'), '#b untouched')
    assert.strictEqual(document.body.innerHTML, before, 'DOM is byte-identical when a target is missing')
    assert.deepStrictEqual(log.scripts, [], 'no script ran')
    check(log.events.includes('htmx:oobAtomicRejected'), 'missing target rejection was reported')
    assert.strictEqual(log.events.filter(name => name.startsWith('htmx:oobBeforeSwap')).length, 0, 'no beforeSwap ran for an invalid batch')
  }

  // 4. nested targets (one operation targets an ancestor of another's target) are rejected
  //    before the page is touched.
  {
    const page = createPage('<div id="main"></div><div id="outer"><div id="inner">old</div></div><div id="c">C0</div>')
    const { document, log } = page
    const outer0 = document.getElementById('outer')
    const inner0 = document.getElementById('inner')
    const before = document.body.innerHTML
    swapAtomic(page, '#main', [
      '<div hx-swap-oob="outerHTML:#outer">O1</div>',
      '<div hx-swap-oob="innerHTML:#outer #inner">I1</div>',
      '<div id="c" hx-swap-oob="innerHTML:#c">C1</div>'
    ].join(''))

    assert.strictEqual(outer0, document.getElementById('outer'), '#outer untouched')
    assert.strictEqual(inner0, document.getElementById('inner'), '#inner untouched')
    assert.strictEqual(document.body.innerHTML, before, 'DOM is byte-identical for ancestor conflict')
    assert.deepStrictEqual(log.scripts, [], 'no script ran')
    check(log.events.includes('htmx:oobAtomicRejected'), 'ancestor conflict rejection was reported')
    check(!log.events.some(name => name.startsWith('htmx:oobBeforeSwap')), 'ancestor conflict is detected before negotiation')
  }

  // 5. a DOM operation throws mid-commit: the original node objects go back and no script
  //    or afterSwap runs.
  {
    const page = createPage('<div id="main"></div><div id="a">A0</div><div id="b">B0</div><div id="c">C0</div>')
    const { document, log } = page
    const a0 = document.getElementById('a')
    const b0 = document.getElementById('b')
    const c0 = document.getElementById('c')
    const before = document.body.innerHTML
    document.body.addEventListener('htmx:oobBeforeSwap', event => {
      if (event.detail.target.id === 'c') {
        const c = document.getElementById('c')
        const parent = c.parentNode
        const original = parent.removeChild.bind(parent)
        parent.removeChild = function (child) {
          if (child === c) throw new Error('forced commit failure')
          return original(child)
        }
      }
    })
    swapAtomic(page, '#main', [
      '<div id="a" hx-swap-oob="innerHTML:#a">A1<script>recordScript("a")</script></div>',
      '<div hx-swap-oob="outerHTML:#b">B1<script>recordScript("b")</script></div>',
      '<div hx-swap-oob="outerHTML:#c">C1<script>recordScript("c")</script></div>'
    ].join(''))

    assert.strictEqual(a0, document.getElementById('a'), 'the original #a object was restored')
    assert.strictEqual(b0, document.getElementById('b'), 'the original #b object was restored')
    assert.strictEqual(c0, document.getElementById('c'), 'the original #c object was restored')
    assert.strictEqual(document.body.innerHTML, before, 'DOM is byte-identical after rollback')
    assert.deepStrictEqual(log.scripts, [], 'no script ran before the rollback')
    check(!log.events.some(name => name.startsWith('htmx:oobAfterSwap')), 'afterSwap was withheld')
    check(log.events.includes('htmx:oobAtomicCommitError'), 'commit error was reported')
  }

  // 6. a response script throws after a successful commit: the visible DOM stays, the
  //    error is reported, and the failure is not rolled back.
  {
    const page = createPage('<div id="main"></div><div id="a">A0</div><div id="b">B0</div>')
    const { document, log } = page
    const a0 = document.getElementById('a')
    const b0 = document.getElementById('b')
    swapAtomic(page, '#main', [
      '<div id="a" hx-swap-oob="innerHTML:#a">A1<script>recordScript("a"); throw new Error("boom")</script></div>',
      '<div id="b" hx-swap-oob="innerHTML:#b">B1<script>recordScript("b")</script></div>'
    ].join(''))

    assert.strictEqual(a0, document.getElementById('a'), 'the committed #a node object stays')
    assert.strictEqual(b0, document.getElementById('b'), 'the committed #b node object stays')
    assert.strictEqual(document.getElementById('a').textContent.includes('A1'), true, 'visible #a content stays')
    assert.strictEqual(document.getElementById('b').textContent.includes('B1'), true, 'visible #b content stays')
    assert.deepStrictEqual(log.scripts, ['a'], 'the throwing script ran and halted later scripts')
    check(log.events.includes('htmx:oobAtomicScriptError'), 'script error was reported')
    check(!log.events.includes('htmx:oobAtomicCommitError'), 'a script error is not a commit error')
  }

  // 7. only innerHTML and outerHTML are accepted swap styles.
  {
    const page = createPage('<div id="main"></div><div id="a">A0</div>')
    const { document, log } = page
    const before = document.body.innerHTML
    swapAtomic(page, '#main', '<div hx-swap-oob="beforeend:#a">x</div>')
    assert.strictEqual(document.body.innerHTML, before, 'unsupported style leaves the DOM untouched')
    check(log.events.includes('htmx:oobAtomicRejected'), 'unsupported style was rejected')
  }

  // 8. the classic (non-atomic) response path still works and is not rejected.
  {
    const page = createPage('<div id="main"></div><div id="a">A0</div><div id="b">B0</div>')
    const { document, log } = page
    swapClassic(page, '#main', [
      '<div id="a" hx-swap-oob="innerHTML:#a">A1</div>',
      '<div hx-swap-oob="outerHTML:#b">B1</div>'
    ].join(''))
    check(log.events.some(name => name.startsWith('htmx:oobAfterSwap')), 'classic path still fires oobAfterSwap')
    check(!log.events.includes('htmx:oobAtomicRejected'), 'classic path never rejects')
    assert.strictEqual(document.getElementById('a').textContent.includes('A1'), true, 'classic path updated #a')
  }
}
