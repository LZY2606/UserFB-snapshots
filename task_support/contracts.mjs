import { readFileSync } from 'node:fs'
import { fileURLToPath } from 'node:url'
import path from 'node:path'

/*
 * Contract suite for the optional `stack: true` Tingle modal handoff.
 *
 * Runs under task_support/run-target.cjs -> target-worker.cjs with the
 * vendored jsdom host (no layout engine). Geometry-dependent checks stub
 * the metrics/rects they need; real rectangle reveal and native wheel
 * isolation are additionally exercised by demo/index.html in a browser.
 */

const here = path.dirname(fileURLToPath(import.meta.url))
const TINGLE_CSS = readFileSync(path.join(here, '..', 'src', 'tingle.css'), 'utf8')

const tick = (ms = 12) => new Promise((resolve) => setTimeout(resolve, ms))

function installCss (w) {
  const style = w.document.createElement('style')
  style.setAttribute('data-tingle-contract-css', '1')
  style.textContent = TINGLE_CSS
  w.document.head.appendChild(style)
}

function makeWindow (createWindow, load, html) {
  const w = createWindow(html || '<button id="launch">Launch</button>')
  installCss(w)
  const tingle = load(w)
  return { w, tingle }
}

function pressEscape (w) {
  w.document.dispatchEvent(new w.KeyboardEvent('keydown', {
    key: 'Escape', code: 'Escape', which: 27, keyCode: 27, bubbles: true, cancelable: true
  }))
}

function pressTab (w, shiftKey = false) {
  w.document.dispatchEvent(new w.KeyboardEvent('keydown', {
    key: 'Tab', code: 'Tab', which: 9, keyCode: 9, bubbles: true, cancelable: true, shiftKey
  }))
}

function scrollEvent (w, node) {
  node.dispatchEvent(new w.Event('scroll', { bubbles: false, cancelable: true }))
}

export default async function contracts ({ check, createWindow, load }) {
  /* =========================================================== */
  /* group: stack — ordering, duplicate open, top-only ownership  */
  /* =========================================================== */
  await check('stack', async (assert) => {
    const { w, tingle } = makeWindow(createWindow, load)
    try {
      const launch = w.document.getElementById('launch')
      launch.focus()

      const makeLayer = (id, label) => {
        const modal = new tingle.modal({ stack: true })
        modal.setContent(
          '<div data-tingle-scroll id="col-' + id + '" style="height:120px;overflow-y:auto">' +
            '<button id="btn-' + id + '">' + label + '</button>' +
            '<div style="height:600px"></div>' +
          '</div>'
        )
        return modal
      }

      const a = makeLayer('a', 'A')
      const b = makeLayer('b', 'B')
      const c = makeLayer('c', 'C')
      a.open()
      b.open()
      c.open()

      assert.equal(w.document.querySelectorAll('.tingle-modal--stack').length, 3)
      assert.equal(a.isOpen(), true)
      assert.equal(b.isOpen(), true)
      assert.equal(c.isOpen(), true)

      // successful-open order is the stack order; presentation follows it
      assert.equal(c.modal.classList.contains('tingle-modal--stack-top'), true)
      assert.equal(a.modal.classList.contains('tingle-modal--stack-paused'), true)
      assert.equal(b.modal.classList.contains('tingle-modal--stack-paused'), true)
      assert.ok(Number(a.modal.style.zIndex) < Number(b.modal.style.zIndex))
      assert.ok(Number(b.modal.style.zIndex) < Number(c.modal.style.zIndex))
      const layerOrder = tingle.stack.getLayers()
      assert.equal(layerOrder.length, 3)
      assert.equal(layerOrder[0], a)
      assert.equal(layerOrder[1], b)
      assert.equal(layerOrder[2], c)
      assert.equal(tingle.stack.top(), c)

      // the top layer owns keyboard focus (first usable control in DOM order
      // is the layer's close button)
      assert.equal(w.document.activeElement, c.modalCloseBtn)

      // repeated open never raises position or moves focus
      const cZ = c.modal.style.zIndex
      c.open()
      assert.equal(c.modal.style.zIndex, cZ)
      assert.equal(w.document.activeElement, c.modalCloseBtn)
      a.open() // re-opening the bottom layer must not bring it forward
      assert.equal(c.modal.classList.contains('tingle-modal--stack-top'), true)
      assert.equal(tingle.stack.top(), c)
      assert.equal(w.document.activeElement, c.modalCloseBtn)

      // one Escape closes exactly the top layer
      pressEscape(w)
      assert.equal(c.isOpen(), false)
      assert.equal(b.isOpen(), true)
      assert.equal(a.isOpen(), true)
      assert.equal(b.modal.classList.contains('tingle-modal--stack-top'), true)
      assert.equal(w.document.activeElement, b.modalCloseBtn)

      // a non-top close button is inert
      a.modalCloseBtn.click()
      assert.equal(a.isOpen(), true)
      assert.equal(b.isOpen(), true)

      // a non-top overlay mousedown is inert
      a.modal.dispatchEvent(new w.MouseEvent('mousedown', { bubbles: true, clientX: 10, clientY: 10 }))
      assert.equal(a.isOpen(), true)

      // the top overlay click closes the top layer (jsdom has no layout;
      // stub the metric the legacy overlay guard reads)
      Object.defineProperty(b.modal, 'clientWidth', { configurable: true, value: 1200 })
      b.modal.dispatchEvent(new w.MouseEvent('mousedown', { bubbles: true, clientX: 500, clientY: 500 }))
      assert.equal(b.isOpen(), false)
      assert.equal(a.isOpen(), true)
      assert.equal(a.modal.classList.contains('tingle-modal--stack-top'), true)
      assert.equal(w.document.activeElement, a.modalCloseBtn)

      // the final Escape exits the stack and returns focus to the entry
      pressEscape(w)
      assert.equal(a.isOpen(), false)
      assert.equal(w.document.activeElement, launch)
      assert.equal(w.document.body.classList.contains('tingle-enabled'), false)

      a.destroy()
      b.destroy()
      c.destroy()
      assert.equal(w.document.querySelectorAll('.tingle-modal').length, 0)
    } finally {
      w.close()
    }
  })

  /* =========================================================== */
  /* group: focus — top input, DOM-order Tab cycle, guard,       */
  /* root fallback, remember/restore                            */
  /* =========================================================== */
  await check('focus', async (assert) => {
    // ---- top-layer input is the live focused control ----
    {
      const { w, tingle } = makeWindow(createWindow, load,
        '<button id="launch">Launch</button><input id="page-search" placeholder="page">')
      try {
        const f = new tingle.modal({ stack: true })
        f.setContent(
          '<input id="f-i1" value="one">' +
          '<button id="f-b1">One</button>' +
          '<button id="f-b5">Five</button>'
        )
        f.open()
        const fI1 = w.document.getElementById('f-i1')
        fI1.focus()
        assert.equal(w.document.activeElement, fI1)

        let inputEvents = 0
        fI1.addEventListener('input', () => { inputEvents += 1 })
        fI1.value = 'typed-in-top'
        fI1.dispatchEvent(new w.Event('input', { bubbles: true }))
        assert.equal(inputEvents, 1)
        assert.equal(f.getContent().querySelector('#f-i1').value, 'typed-in-top')

        // ordinary character keys are not hijacked by the stack handler
        fI1.dispatchEvent(new w.KeyboardEvent('keydown', { key: 'a', bubbles: true, cancelable: true }))
        assert.equal(f.isOpen(), true)
        f.destroy()
      } finally {
        w.close()
      }
    }

    // ---- Tab / Shift+Tab cycle in DOM order with exclusions ----
    {
      const { w, tingle } = makeWindow(createWindow, load)
      try {
        const f = new tingle.modal({ stack: true })
        f.setContent(
          '<div data-tingle-scroll id="f-col">' +
            '<input id="f-i1" value="one">' +
            '<button id="f-b1">One</button>' +
            '<input id="f-i2" disabled value="disabled">' +
            '<button id="f-b2" hidden>Hidden</button>' +
            '<div id="f-disp" style="display:none"><button id="f-b3">DisplayNone</button></div>' +
            '<div id="f-vis" style="visibility:hidden"><button id="f-b4">VisHidden</button></div>' +
            '<button id="f-b5">Five</button>' +
            '<div id="f-tab" tabindex="0">tab-div</div>' +
          '</div>'
        )
        f.open()
        // first usable control in DOM order is the close button
        assert.equal(w.document.activeElement, f.modalCloseBtn)

        const fI1 = w.document.getElementById('f-i1')
        const fB1 = w.document.getElementById('f-b1')
        const fB5 = w.document.getElementById('f-b5')
        const fTab = w.document.getElementById('f-tab')

        // reverse Tab from f-b1 lands on the preceding content input
        fB1.focus()
        pressTab(w, true)
        assert.equal(w.document.activeElement, fI1)

        // reverse Tab walks onto the close button, then wraps to the last
        // usable control (tabindex=0, no positive-tabindex requirement)
        pressTab(w, true)
        assert.equal(w.document.activeElement, f.modalCloseBtn)
        pressTab(w, true)
        assert.equal(w.document.activeElement, fTab)

        // forward wrap and skipped unusable controls
        pressTab(w, false)
        assert.equal(w.document.activeElement, f.modalCloseBtn)
        pressTab(w, false)
        assert.equal(w.document.activeElement, fI1)
        fB1.focus()
        pressTab(w, false)
        assert.equal(w.document.activeElement, fB5) // disabled/hidden/none skipped

        // full forward sweep records exactly the DOM-order usable set
        f.modalCloseBtn.focus()
        const seen = []
        for (let i = 0; i < 5; i++) {
          pressTab(w, false)
          const active = w.document.activeElement
          seen.push(active === f.modalCloseBtn ? '__close' : active.id)
        }
        assert.deepEqual(seen, ['f-i1', 'f-b1', 'f-b5', 'f-tab', '__close'])

        f.destroy()
      } finally {
        w.close()
      }
    }

    // ---- no controls: window root is the focus landing point ----
    {
      const { w, tingle } = makeWindow(createWindow, load)
      try {
        const g = new tingle.modal({ stack: true, closeMethods: [] })
        g.setContent('<p>Just text, no controls.</p>')
        g.open()
        assert.equal(w.document.activeElement, g.modal)
        assert.equal(g.modal.getAttribute('tabindex'), '-1')
        pressTab(w, false)
        assert.equal(w.document.activeElement, g.modal)
        pressTab(w, true)
        assert.equal(w.document.activeElement, g.modal)
        g.destroy()
      } finally {
        w.close()
      }
    }

    // ---- script focus on background / paused layer is pulled back; ----
    // ---- returning to a layer restores its remembered control ----
    {
      const { w, tingle } = makeWindow(createWindow, load,
        '<button id="launch">Launch</button><input id="page-search">')
      try {
        const launch = w.document.getElementById('launch')
        launch.focus()

        const f = new tingle.modal({ stack: true })
        f.setContent('<input id="h-f1"><button id="h-f2">F2</button>')
        f.open()
        const f1 = w.document.getElementById('h-f1')
        f1.focus() // user lands on f1 before the next layer opens

        const h = new tingle.modal({ stack: true })
        h.setContent('<input id="h-h1"><button id="h-h2">H2</button>')
        h.open()
        const h1 = w.document.getElementById('h-h1')
        h1.focus()
        assert.equal(w.document.activeElement, h1)

        w.document.getElementById('page-search').focus()
        assert.equal(w.document.activeElement, h1, 'background focus must be pulled to top')

        launch.focus()
        assert.equal(w.document.activeElement, h1, 'entry focus must be pulled to top')

        f1.focus() // script focuses a paused layer
        assert.equal(w.document.activeElement, h1, 'paused-layer focus must be pulled to top')

        // closing the top returns focus to the remembered f1
        pressEscape(w)
        assert.equal(h.isOpen(), false)
        assert.equal(f.isOpen(), true)
        assert.equal(w.document.activeElement, f1)

        // last exit returns to the pre-stack entry
        pressEscape(w)
        assert.equal(f.isOpen(), false)
        assert.equal(w.document.activeElement, launch)

        f.destroy()
        h.destroy()
      } finally {
        w.close()
      }
    }

    // ---- remembered control gone after content replacement: fall back ----
    {
      const { w, tingle } = makeWindow(createWindow, load, '<button id="launch">Launch</button>')
      try {
        const launch = w.document.getElementById('launch')
        launch.focus()

        const i = new tingle.modal({ stack: true })
        i.setContent('<input id="i-inp">')
        i.open()
        w.document.getElementById('i-inp').focus()

        const j = new tingle.modal({ stack: true })
        j.setContent('<button id="j-btn">J</button>')
        j.open()

        // replace the paused layer's content: the saved input is detached
        i.setContent('<p>replaced, no input</p>')
        await tick()

        pressEscape(w) // close j -> resume i
        assert.equal(j.isOpen(), false)
        assert.equal(w.document.activeElement, i.modalCloseBtn, 'first usable control fallback')

        pressEscape(w) // close i -> entry
        assert.equal(w.document.activeElement, launch)
        i.destroy()
        j.destroy()
      } finally {
        w.close()
      }
    }
  })

  /* =========================================================== */
  /* group: scroll — markers, freeze snapshots, rollback,        */
  /* clipping, mutation ownership, minimal reveal               */
  /* =========================================================== */
  await check('scroll', async (assert) => {
    // ---- freeze snapshots + scroll-event rollback + overflow lock ----
    {
      const { w, tingle } = makeWindow(createWindow, load)
      try {
        const a = new tingle.modal({ stack: true })
        a.setContent(
          '<div id="s-col" data-tingle-scroll style="height:100px;overflow-y:auto;overflow-x:hidden">' +
            '<div style="height:1000px"></div></div>'
        )
        const b = new tingle.modal({ stack: true })
        b.setContent('<button id="b-ok">ok</button>')
        a.open()

        const col = w.document.getElementById('s-col')
        col.scrollTop = 120 // simulated user position
        b.open() // a becomes paused

        assert.equal(col.classList.contains('tingle-scroll-frozen'), true)
        assert.equal(col.style.getPropertyValue('overflow-y'), 'hidden')
        assert.equal(col.style.getPropertyPriority('overflow-y'), 'important')
        assert.equal(col.style.getPropertyValue('overflow-x'), 'hidden')
        assert.equal(col.style.getPropertyPriority('overflow-x'), 'important')

        // scroll attempts while paused are rolled back to the snapshot
        col.scrollTop = 999
        scrollEvent(w, col)
        assert.equal(col.scrollTop, 120)

        // the window root is itself a scroll area
        a.modal.scrollTop = 50
        scrollEvent(w, a.modal)
        assert.equal(a.modal.scrollTop, 0)

        // wheel blocking is armed on paused layers
        const wheel = new w.Event('wheel', { bubbles: true, cancelable: true })
        col.dispatchEvent(wheel)
        assert.equal(wheel.defaultPrevented, true)

        // the active top layer is not frozen: its root scroll is untouched
        b.modal.scrollTop = 7
        scrollEvent(w, b.modal)
        assert.equal(b.modal.scrollTop, 7)

        // resume: original inline overflow (and priority) returns
        b.close()
        assert.equal(b.isOpen(), false)
        assert.equal(col.style.getPropertyValue('overflow-y'), 'auto')
        assert.equal(col.style.getPropertyPriority('overflow-y'), '')
        assert.equal(col.style.getPropertyValue('overflow-x'), 'hidden')
        assert.equal(col.style.getPropertyPriority('overflow-x'), '')
        // jsdom reports zero layout ranges, so the saved offset clips to 0
        assert.equal(col.scrollTop, 0)

        a.destroy()
        b.destroy()
      } finally {
        w.close()
      }
    }

    // ---- snapshot offsets are clipped to the current real range and ----
    // ---- original inline overflow priorities are restored ----
    {
      const { w, tingle } = makeWindow(createWindow, load)
      try {
        const p = new tingle.modal({ stack: true })
        p.setContent(
          '<div id="clip-col" data-tingle-scroll style="overflow-y: scroll !important;overflow-x:auto">' +
            '<div style="height:2000px;width:2000px"></div></div>'
        )
        const q = new tingle.modal({ stack: true })
        q.setContent('<button>q</button>')
        p.open()

        const clip = w.document.getElementById('clip-col')
        clip.scrollTop = 900
        clip.scrollLeft = 700
        q.open() // snapshot: top 900 / left 700, overflow-y scroll !important

        // simulate the layout ranges the DOM baseline lacks
        Object.defineProperty(clip, 'scrollHeight', { configurable: true, value: 800 })
        Object.defineProperty(clip, 'clientHeight', { configurable: true, value: 300 }) // maxTop 500
        Object.defineProperty(clip, 'scrollWidth', { configurable: true, value: 600 })
        Object.defineProperty(clip, 'clientWidth', { configurable: true, value: 200 }) // maxLeft 400

        q.close() // resume p -> clip + restore

        assert.equal(clip.scrollTop, 500)
        assert.equal(clip.scrollLeft, 400)
        assert.equal(clip.style.getPropertyValue('overflow-y'), 'scroll')
        assert.equal(clip.style.getPropertyPriority('overflow-y'), 'important')
        assert.equal(clip.style.getPropertyValue('overflow-x'), 'auto')
        assert.equal(clip.style.getPropertyPriority('overflow-x'), '')

        p.destroy()
        q.destroy()
      } finally {
        w.close()
      }
    }

    // ---- regions added / marked while paused are frozen after the ----
    // ---- MutationObserver round plus a microtask checkpoint; marker ----
    // ---- removal hands ownership back ----
    {
      const { w, tingle } = makeWindow(createWindow, load)
      try {
        const r = new tingle.modal({ stack: true })
        r.setContent('<div id="r-host"></div>')
        const s = new tingle.modal({ stack: true })
        s.setContent('<button>s</button>')
        r.open()
        s.open() // r paused

        const host = w.document.getElementById('r-host')

        const late = w.document.createElement('div')
        late.id = 'late-col'
        late.setAttribute('data-tingle-scroll', '')
        late.style.height = '80px'
        host.appendChild(late)

        const attrCol = w.document.createElement('div')
        attrCol.id = 'attr-col'
        host.appendChild(attrCol)
        attrCol.setAttribute('data-tingle-scroll', 'on')

        await tick()

        assert.equal(late.classList.contains('tingle-scroll-frozen'), true)
        assert.equal(late.style.getPropertyPriority('overflow-y'), 'important')
        assert.equal(attrCol.classList.contains('tingle-scroll-frozen'), true)
        assert.equal(attrCol.style.getPropertyPriority('overflow-y'), 'important')

        // a freshly added region owns a fresh zero snapshot
        late.scrollTop = 42
        scrollEvent(w, late)
        assert.equal(late.scrollTop, 0)

        // removing the marker releases the region and restores inline overflow
        late.removeAttribute('data-tingle-scroll')
        await tick()
        assert.equal(late.classList.contains('tingle-scroll-frozen'), false)
        assert.equal(late.style.getPropertyValue('overflow-y'), '')
        assert.equal(late.style.getPropertyPriority('overflow-y'), '')

        s.close()
        assert.equal(r.isOpen(), true)
        r.destroy()
        s.destroy()
      } finally {
        w.close()
      }
    }

    // ---- minimal rectangle reveal is scoped to this layer's areas ----
    {
      const { w, tingle } = makeWindow(createWindow, load)
      try {
        const rv = new tingle.modal({ stack: true })
        rv.setContent(
          '<div id="rev-area" data-tingle-scroll style="overflow:auto;height:100px">' +
            '<button id="rev-t">deep target</button></div>'
        )
        const rc = new tingle.modal({ stack: true })
        rc.setContent('<button>cover</button>')
        rv.open()

        const area = w.document.getElementById('rev-area')
        const target = w.document.getElementById('rev-t')
        target.focus() // remembered for the resume handoff
        rc.open() // rv paused

        // stub real geometry: target lies 400px below the visible band
        area.getBoundingClientRect = () => ({ left: 0, top: 0, right: 800, bottom: 100, width: 800, height: 100 })
        target.getBoundingClientRect = () => ({ left: 10, top: 500, right: 100, bottom: 540, width: 90, height: 40 })
        Object.defineProperty(area, 'clientWidth', { configurable: true, value: 800 })
        Object.defineProperty(area, 'clientHeight', { configurable: true, value: 100 })
        Object.defineProperty(area, 'scrollWidth', { configurable: true, value: 1000 })
        Object.defineProperty(area, 'scrollHeight', { configurable: true, value: 1000 })

        rc.close() // resume rv -> clipped snapshot restore + focus reveal
        // minimal vertical displacement: 500 + 40 - 100 = 440
        assert.equal(area.scrollTop, 440)

        // horizontal minimal displacement through the Tab focus path
        target.getBoundingClientRect = () => ({ left: 900, top: 10, right: 990, bottom: 50, width: 90, height: 40 })
        area.scrollLeft = 0
        rv.modalCloseBtn.focus()
        pressTab(w, false) // close button -> rev-t
        assert.equal(w.document.activeElement, target)
        // 900 + 90 - 800 = 190, within maxLeft 200
        assert.equal(area.scrollLeft, 190)

        rv.destroy()
        rc.destroy()
      } finally {
        w.close()
      }
    }
  })

  /* =========================================================== */
  /* group: lifecycle — non-top destroy, content replacement   */
  /* with same-id no inheritance, veto cancel, page lock        */
  /* =========================================================== */
  await check('lifecycle', async (assert) => {
    // ---- destroying a non-top layer: focus/scroll-lock untouched ----
    {
      const { w, tingle } = makeWindow(createWindow, load)
      try {
        Object.defineProperty(w, 'pageYOffset', { configurable: true, value: 420 })
        const launch = w.document.getElementById('launch')
        launch.focus()

        const l1 = new tingle.modal({ stack: true })
        l1.setContent(
          '<div data-tingle-scroll id="l1-col" style="height:100px;overflow:auto">' +
            '<div style="height:800px"></div></div><button id="l1-btn">L1</button>'
        )
        const l2 = new tingle.modal({
          stack: true,
          beforeClose () { return false } // would veto a normal close
        })
        l2.setContent('<button id="l2-btn">L2</button>')
        const l3 = new tingle.modal({ stack: true })
        l3.setContent('<input id="l3-inp"><button id="l3-btn">L3</button>')

        l1.open()
        l2.open()
        l3.open()
        const l3Inp = w.document.getElementById('l3-inp')
        l3Inp.focus()
        const activeBeforeDestroy = w.document.activeElement
        const requestsBefore = w.scrollRequests.length

        // remove the middle layer forcefully
        l2.destroy()

        assert.equal(l2.modal, null)
        assert.equal(w.document.querySelectorAll('.tingle-modal').length, 2)
        assert.equal(l1.isOpen(), true)
        assert.equal(l3.isOpen(), true)
        assert.equal(l3.modal.classList.contains('tingle-modal--stack-top'), true)
        assert.equal(w.document.activeElement, activeBeforeDestroy, 'focus must not move')
        assert.equal(w.document.activeElement, l3Inp)

        // page lock stays held by the remaining stack
        assert.equal(w.document.body.classList.contains('tingle-enabled'), true)
        assert.equal(w.document.body.style.top, '-420px')
        assert.equal(w.scrollRequests.length, requestsBefore, 'no page scroll restore early')

        // the lower layer remains frozen
        const l1col = w.document.getElementById('l1-col')
        assert.equal(l1col.style.getPropertyPriority('overflow-y'), 'important')

        // destroying the top hands focus back to the surviving bottom layer
        l3.destroy()
        assert.equal(l3.modal, null)
        assert.equal(l1.isOpen(), true)
        assert.equal(l1.modal.classList.contains('tingle-modal--stack-top'), true)
        assert.equal(w.document.activeElement, l1.modalCloseBtn)

        // last exit restores page lock, scroll position and entry focus
        l1.destroy()
        assert.equal(w.document.querySelectorAll('.tingle-modal').length, 0)
        assert.equal(w.document.body.classList.contains('tingle-enabled'), false)
        assert.equal(w.document.activeElement, launch)
        assert.equal(w.document.body.style.getPropertyValue('top'), '')
        const lastRequest = w.scrollRequests[w.scrollRequests.length - 1]
        assert.ok(lastRequest && lastRequest[0] && lastRequest[0].top === 420)
      } finally {
        w.close()
      }
    }

    // ---- setContent replacement while paused: ownership, same id ----
    // ---- must not inherit the old node's snapshot; footer survives ----
    {
      const { w, tingle } = makeWindow(createWindow, load)
      try {
        let footerClicks = 0
        const c1 = new tingle.modal({ stack: true, footer: true })
        c1.setContent(
          '<div id="old-col" data-tingle-scroll style="height:80px;overflow:auto">' +
            '<button id="old-btn">old</button></div>'
        )
        const footerBtn = c1.addFooterBtn('Save', 'tingle-btn--primary', () => { footerClicks += 1 })
        const c2 = new tingle.modal({ stack: true })
        c2.setContent('<button id="c2-btn">c2</button>')

        c1.open()
        const oldCol = w.document.getElementById('old-col')
        oldCol.scrollTop = 500 // old snapshot
        c2.open() // c1 paused

        const replacement = w.document.createElement('section')
        replacement.innerHTML =
          '<div id="old-col" data-tingle-scroll style="height:80px;overflow:auto">' +
          '<button id="new-btn">new</button></div>'
        c1.setContent(replacement)
        await tick()

        const newCol = c1.getContent().querySelector('#old-col')
        assert.notEqual(newCol, oldCol, 'a new node with the same id is a distinct node')
        assert.equal(oldCol.isConnected, false)
        assert.equal(newCol.classList.contains('tingle-scroll-frozen'), true)

        // the same-id replacement must start from its own zero snapshot,
        // not inherit the old node's saved scrollTop of 500
        newCol.scrollTop = 123
        scrollEvent(w, newCol)
        assert.equal(newCol.scrollTop, 0)

        // footer and its callback survive setContent
        assert.equal(c1.getFooterContent().contains(footerBtn), true)
        footerBtn.click()
        assert.equal(footerClicks, 1)

        // closing the cover resumes c1 and restores its close-button focus
        c2.close()
        assert.equal(c2.isOpen(), false)
        assert.equal(w.document.activeElement, c1.modalCloseBtn)

        // string content replacement on the active layer keeps working
        c1.setContent('<input id="str-inp">')
        assert.ok(c1.getContent().querySelector('#str-inp'))

        c1.destroy()
        c2.destroy()
      } finally {
        w.close()
      }
    }

    // ---- beforeClose synchronous veto: stack and snapshots unchanged ----
    {
      const { w, tingle } = makeWindow(createWindow, load)
      try {
        let permit = false
        let closeCalls = 0
        let onCloseCalls = 0

        const v1 = new tingle.modal({ stack: true })
        v1.setContent(
          '<div data-tingle-scroll id="v1-col" style="height:80px;overflow:auto">' +
            '<div style="height:900px"></div></div><input id="v1-inp">'
        )
        const v2 = new tingle.modal({
          stack: true,
          beforeClose () { closeCalls += 1; return permit },
          onClose () { onCloseCalls += 1 }
        })
        v2.setContent('<input id="v2-inp"><button id="v2-btn">v2</button>')

        v1.open()
        const v1col = w.document.getElementById('v1-col')
        v1col.scrollTop = 333
        w.document.getElementById('v1-inp').focus()
        v2.open() // v1 snapshot 333

        const v2inp = w.document.getElementById('v2-inp')
        v2inp.focus()
        const activeBefore = w.document.activeElement

        pressEscape(w) // vetoed
        assert.equal(closeCalls, 1)
        assert.equal(v2.isOpen(), true)
        assert.equal(w.document.activeElement, activeBefore)
        assert.equal(w.document.activeElement, v2inp)
        assert.equal(v2.modal.classList.contains('tingle-modal--stack-top'), true)
        assert.equal(v1.modal.classList.contains('tingle-modal--stack-paused'), true)
        assert.equal(onCloseCalls, 0)

        // the paused layer's snapshot is still intact
        v1col.scrollTop = 1
        scrollEvent(w, v1col)
        assert.equal(v1col.scrollTop, 333)

        // programmatic close is vetoed too, synchronously
        v2.close()
        assert.equal(closeCalls, 2)
        assert.equal(v2.isOpen(), true)
        assert.equal(w.document.activeElement, v2inp)
        assert.equal(onCloseCalls, 0)

        // once permitted, one Escape closes exactly v2 and hands back
        permit = true
        pressEscape(w)
        assert.equal(v2.isOpen(), false)
        assert.equal(onCloseCalls, 1)
        assert.equal(v1.isOpen(), true)
        assert.equal(w.document.activeElement, w.document.getElementById('v1-inp'))

        v1.destroy()
        v2.destroy()
      } finally {
        w.close()
      }
    }
  })
}
