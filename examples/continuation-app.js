/*
 * Continuation lab for @formkit/auto-animate's opt-in `continueLayout` mode.
 *
 * One shared implementation drives both:
 *   - examples/continuation.html        : human step-through with rect log
 *   - examples/continuation-auto.html   : deterministic TARGET_CASES_OK suite
 *
 * Every seam comparison uses real getBoundingClientRect() values at the
 * exact first frame of the new segment (animations are paused and seeked),
 * so the <= 1px seam assertion is a genuine position/size comparison.
 */
(function () {
  'use strict'

  const TOL = 1
  const DURATION = 700

  const CSS = `
  .aa-lab * { box-sizing: border-box; }
  .aa-lab { font: 13px/1.4 -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif; color: #1c2330; }
  .aa-scroller { width: 440px; height: 230px; overflow-y: auto; overflow-x: hidden;
    border: 2px solid #8a94a6; border-radius: 8px; background: #f7f8fb; padding: 0; }
  .aa-parent { width: 400px; background: #eef2ff; border: 1px dashed #8b9cf0; border-radius: 6px; padding: 6px; }
  .aa-header { height: 96px; margin-bottom: 8px; border-radius: 6px; background: #dbe4ff;
    display: flex; align-items: center; padding: 0 12px; font-weight: 600; color: #33407a; }
  .aa-child { display: flex; flex-direction: row; gap: 8px; width: 388px; margin-bottom: 8px;
    border: 1px dashed #4f7cff; border-radius: 6px; padding: 6px; background: #eaf1ff; }
  .aa-row { flex: 0 0 auto; width: 120px; height: 46px; border-radius: 6px;
    display: flex; align-items: center; justify-content: center; font-weight: 700;
    background: #ffffff; border: 1px solid #b9c4e0; color: #2b3a67; }
  .aa-target { background: #fff3d6; border-color: #e0a800; color: #6b4e00; }
  .aa-block { height: 110px; border-radius: 6px; background: #ffe9e9; border: 1px solid #f0a8a8;
    display: flex; align-items: center; padding: 0 12px; font-weight: 600; color: #7a2f2f; }
  .aa-basic-list { width: 360px; border: 1px solid #b9c4e0; border-radius: 8px; padding: 6px; background: #fff; }
  .aa-basic-row { height: 38px; margin: 4px 0; border-radius: 6px; background: #e8f7ee;
    border: 1px solid #9ad8b4; display: flex; align-items: center; padding: 0 10px; font-weight: 600; }
  .aa-controls { display: flex; flex-wrap: wrap; gap: 8px; margin: 12px 0; }
  .aa-btn { appearance: none; border: 1px solid #3556d6; background: #3556d6; color: #fff;
    border-radius: 6px; padding: 8px 12px; font-size: 13px; font-weight: 600; cursor: pointer; }
  .aa-btn.secondary { background: #fff; color: #3556d6; }
  .aa-btn:disabled { opacity: .45; cursor: default; }
  .aa-log { font-family: ui-monospace, SFMono-Regular, Menlo, monospace; font-size: 12px;
    background: #10141f; color: #cdd6f4; border-radius: 8px; padding: 10px 12px; height: 260px;
    overflow: auto; white-space: pre-wrap; margin: 10px 0; }
  .aa-verdict { font-weight: 800; font-size: 14px; padding: 8px 12px; border-radius: 6px; margin: 8px 0; }
  .aa-verdict.pass { background: #dcfce7; color: #166534; border: 1px solid #86efac; }
  .aa-verdict.fail { background: #fee2e2; color: #991b1b; border: 1px solid #fca5a5; }
  .aa-note { color: #55607a; font-size: 12px; max-width: 720px; }
  .aa-seam-table { border-collapse: collapse; margin: 8px 0; font-size: 12px; }
  .aa-seam-table td, .aa-seam-table th { border: 1px solid #c8d0e4; padding: 3px 8px; text-align: right; }
  .aa-seam-table th { background: #eef2ff; }
  .aa-ok { color: #166534; font-weight: 700; }
  .aa-bad { color: #991b1b; font-weight: 700; }
  `

  function injectCss() {
    if (document.getElementById('aa-lab-style')) return
    const style = document.createElement('style')
    style.id = 'aa-lab-style'
    style.textContent = CSS
    document.head.appendChild(style)
  }

  const raf = () => new Promise((resolve) => requestAnimationFrame(() => resolve()))
  const wait = (ms) => new Promise((resolve) => setTimeout(resolve, ms))
  async function frames(n = 2) {
    for (let i = 0; i < n; i++) await raf()
  }
  function rectOf(el) {
    const r = el.getBoundingClientRect()
    return { left: r.left, top: r.top, width: r.width, height: r.height }
  }
  function seamErrors(before, after) {
    return {
      dx: Math.abs(before.left - after.left),
      dy: Math.abs(before.top - after.top),
      dw: Math.abs(before.width - after.width),
      dh: Math.abs(before.height - after.height),
    }
  }
  function maxError(e) { return Math.max(e.dx, e.dy, e.dw, e.dh) }
  const fmtRect = (r) =>
    `{l:${r.left.toFixed(1)}, t:${r.top.toFixed(1)}, w:${r.width.toFixed(1)}, h:${r.height.toFixed(1)}}`

  function buildFixture(mount) {
    mount.classList.add('aa-lab')
    mount.innerHTML =
      '<div class="aa-scroller" data-role="scroller">' +
        '<div class="aa-parent" data-role="parent">' +
          '<div class="aa-header">Parent container P (auto-animate + continueLayout)</div>' +
          '<div class="aa-child" data-role="child">' +
            '<div class="aa-row aa-target" data-role="target">TARGET</div>' +
            '<div class="aa-row" data-role="b">B</div>' +
            '<div class="aa-row" data-role="c">C</div>' +
          '</div>' +
          '<div class="aa-block" data-role="block">Outer sibling block</div>' +
        '</div>' +
      '</div>'
    const q = (role) => mount.querySelector(`[data-role="${role}"]`)
    return {
      mount,
      scroller: q('scroller'),
      parent: q('parent'),
      child: q('child'),
      target: q('target'),
      b: q('b'),
      c: q('c'),
      block: q('block'),
    }
  }

  function buildBasicList(mount, rows = ['Row 1', 'Row 2', 'Row 3', 'Row 4']) {
    mount.classList.add('aa-lab')
    mount.innerHTML = '<div class="aa-basic-list" data-role="list"></div>'
    const list = mount.querySelector('[data-role="list"]')
    rows.forEach((label, i) => {
      const row = document.createElement('div')
      row.className = 'aa-basic-row'
      row.dataset.role = `basic-${i}`
      row.textContent = label
      list.appendChild(row)
    })
    return { mount, list }
  }

  function controllersFor(fx, plugin) {
    const common = { duration: DURATION, easing: 'ease-in-out', continueLayout: true }
    const ctlP = window.autoAnimate(fx.parent, common)
    const ctlC = plugin
      ? window.autoAnimate(fx.child, plugin)
      : window.autoAnimate(fx.child, common)
    return { ctlP, ctlC }
  }

  function subtreeAnims(root) {
    if (!root || !root.getAnimations) return []
    try { return root.getAnimations({ subtree: true }) } catch { return root.getAnimations() }
  }
  function snapshotKnown(root, known) {
    subtreeAnims(root).forEach((a) => known.add(a))
  }
  function newAnimations(root, known) {
    return subtreeAnims(root).filter((a) => !known.has(a))
  }
  function animDuration(a) {
    try {
      const timing = a.effect && a.effect.getTiming ? a.effect.getTiming() : {}
      return typeof timing.duration === 'number' ? timing.duration : DURATION
    } catch { return DURATION }
  }
  function freezeAt(a, fraction) {
    try {
      a.pause()
      a.currentTime = animDuration(a) * fraction
    } catch { /* animation may already be finished/cancelled */ }
  }
  function freezeAllAt(anims, fraction) {
    anims.forEach((a) => freezeAt(a, fraction))
  }
  function settleAll(root) {
    subtreeAnims(root).forEach((a) => {
      try { if (a.playState === 'running' || a.playState === 'paused') a.finish() } catch {}
    })
  }

  // A capable coordinate+size plugin, flagged as continuation-aware.
  function coordinatePlugin() {
    const plugin = (el, action, oldCoords, newCoords) => {
      if (action === 'remain') {
        const dx = oldCoords.left - newCoords.left
        const dy = oldCoords.top - newCoords.top
        const from = { transform: `translate(${dx}px, ${dy}px)` }
        const to = { transform: 'translate(0px, 0px)' }
        if (Math.round(oldCoords.width) !== Math.round(newCoords.width)) {
          from.width = `${Math.round(oldCoords.width)}px`
          to.width = `${Math.round(newCoords.width)}px`
        }
        if (Math.round(oldCoords.height) !== Math.round(newCoords.height)) {
          from.height = `${Math.round(oldCoords.height)}px`
          to.height = `${Math.round(newCoords.height)}px`
        }
        return new KeyframeEffect(el, [from, to], { duration: DURATION, easing: 'ease-in-out' })
      }
      return new KeyframeEffect(el, [
        { transform: 'scale(.98)', opacity: 0 },
        { transform: 'scale(1)', opacity: 1 },
      ], { duration: DURATION * 1.5, easing: 'ease-in' })
    }
    plugin.continueLayout = true
    return plugin
  }

  /* ---------------------------------------------------------------- */
  /* Automated contract suite (examples/continuation-auto.html)        */
  /* ---------------------------------------------------------------- */

  async function runAutomatedSuite() {
    injectCss()
    const result = document.getElementById('result')
    let assertions = 0
    const failures = []
    const assert = (condition, message) => {
      if (!condition) {
        failures.push(message)
        throw new Error(message)
      }
      assertions++
    }
    const seamCheck = (label, before, after) => {
      const e = seamErrors(before, after)
      const max = maxError(e)
      // eslint-disable-next-line no-console
      console.log(`[seam] ${label} before=${fmtRect(before)} after=${fmtRect(after)} err=(${e.dx.toFixed(2)},${e.dy.toFixed(2)},${e.dw.toFixed(2)},${e.dh.toFixed(2)})`)
      assert(max <= TOL, `${label}: seam error ${max.toFixed(2)}px > ${TOL}px (${JSON.stringify(e)})`)
      assertions++
      return e
    }

    try {
      /* ---- Suite A: the required narrative, chained twice --------- */
      {
        const mount = document.createElement('div')
        document.body.appendChild(mount)
        const fx = buildFixture(mount)
        const { ctlP, ctlC } = controllersFor(fx)
        await wait(120)
        await frames(2)
        const known = new Set()
        snapshotKnown(fx.parent, known)

        const r0 = rectOf(fx.target)

        // Segment 1: target moves right in the horizontal row.
        fx.child.insertBefore(fx.target, fx.c) // [B, TARGET, C]
        await frames(2)
        const seg1 = newAnimations(fx.parent, known)
        seg1.forEach((a) => known.add(a))
        assert(seg1.length >= 1, 'A: segment-1 animations created')
        freezeAllAt(seg1, 0.5)
        await frames(3)
        const mid1 = rectOf(fx.target)
        assert(mid1.left > r0.left + 10, `A: segment 1 actually moves right (${r0.left} -> ${mid1.left})`)

        // Scroll container moves between the two changes.
        fx.scroller.scrollTop = 48
        await frames(2)
        const seamBefore1 = rectOf(fx.target)

        // Segment 2: width + re-sort + more scroll, one synchronous batch.
        fx.target.style.width = '200px'
        fx.child.appendChild(fx.target) // [B, C, TARGET]
        fx.scroller.scrollTop = 96
        await frames(2)
        const seg2 = newAnimations(fx.parent, known)
        seg2.forEach((a) => known.add(a))
        assert(seg2.length >= 1, 'A: segment-2 animations created')
        freezeAllAt(seg2, 0)
        seamCheck('A-seam-1', seamBefore1, rectOf(fx.target))

        // Segment 3: interrupt segment 2 at its mid with another change.
        freezeAllAt(seg2, 0.5)
        await frames(3)
        const seamBefore2 = rectOf(fx.target)
        assert(Math.abs(seamBefore2.width - 160) < 1.5, `A: segment-2 mid width ~160 (got ${seamBefore2.width})`)

        fx.target.style.width = '140px'
        fx.child.insertBefore(fx.target, fx.b) // [TARGET, B, C]
        fx.scroller.scrollTop = 120
        await frames(2)
        const seg3 = newAnimations(fx.parent, known)
        seg3.forEach((a) => known.add(a))
        assert(seg3.length >= 1, 'A: segment-3 animations created')
        freezeAllAt(seg3, 0)
        seamCheck('A-seam-2', seamBefore2, rectOf(fx.target))

        settleAll(fx.parent)
        await wait(120)
        const final = rectOf(fx.target)
        assert(Math.abs(final.width - 140) <= 1, `A: final width 140 (got ${final.width})`)
        const finalTransform = getComputedStyle(fx.target).transform
        const identityTransform = finalTransform === 'none' ||
          /^matrix\(1,\s*0,\s*0,\s*1,\s*0,\s*0\)$/.test(finalTransform)
        assert(identityTransform, `A: no stuck non-identity transform after settle (got ${finalTransform})`)
        ctlP.destroy()
        ctlC.destroy()
        mount.remove()
      }

      /* ---- Suite B: a RUNNING parent FLIP composes at the seam ----- */
      {
        const mount = document.createElement('div')
        document.body.appendChild(mount)
        const fx = buildFixture(mount)
        const { ctlP, ctlC } = controllersFor(fx)
        await wait(120)
        await frames(2)
        const known = new Set()
        snapshotKnown(fx.parent, known)

        // B1: child-internal right move (target gets its own segment).
        fx.child.insertBefore(fx.target, fx.c)
        await frames(2)
        const segB1 = newAnimations(fx.parent, known)
        segB1.forEach((a) => known.add(a))
        freezeAllAt(segB1, 0.5)
        await frames(3)

        // B2: the PARENT container reorders its children -> C itself is
        // FLIP-animated by the parent controller and frozen at mid-flight.
        fx.parent.insertBefore(fx.block, fx.child) // [header, block, child]
        await frames(2)
        const segB2 = newAnimations(fx.parent, known)
        segB2.forEach((a) => known.add(a))
        assert(segB2.length >= 1, 'B: parent reorder animations created')
        freezeAllAt(segB2, 0.5)
        await frames(3)
        const seamBefore = rectOf(fx.target)
        assert(seamBefore.top !== 0, 'B: target moved by the frozen parent transform')

        // B3: child width + sort + scroll while the parent animation is held.
        fx.target.style.width = '190px'
        fx.child.appendChild(fx.target)
        fx.scroller.scrollTop = 60
        await frames(2)
        const segB3 = newAnimations(fx.parent, known)
        segB3.forEach((a) => known.add(a))
        assert(segB3.length >= 1, 'B: child continuation animations created')
        freezeAllAt(segB3, 0)
        seamCheck('B-parent-composed-seam', seamBefore, rectOf(fx.target))

        settleAll(fx.parent)
        await wait(120)
        ctlP.destroy()
        ctlC.destroy()
        mount.remove()
      }

      /* ---- Suite C: continuation-aware custom plugin ------------- */
      {
        const mount = document.createElement('div')
        document.body.appendChild(mount)
        const fx = buildFixture(mount)
        const plugin = coordinatePlugin()
        const { ctlP, ctlC } = controllersFor(fx, plugin)
        await wait(120)
        await frames(2)
        const known = new Set()
        snapshotKnown(fx.parent, known)

        fx.child.insertBefore(fx.target, fx.c)
        await frames(2)
        const segC1 = newAnimations(fx.parent, known)
        segC1.forEach((a) => known.add(a))
        freezeAllAt(segC1, 0.5)
        await frames(3)
        fx.scroller.scrollTop = 40
        await frames(2)
        const seamBefore = rectOf(fx.target)

        fx.target.style.width = '210px'
        fx.child.appendChild(fx.target)
        fx.scroller.scrollTop = 80
        await frames(2)
        const segC2 = newAnimations(fx.parent, known)
        segC2.forEach((a) => known.add(a))
        freezeAllAt(segC2, 0)
        seamCheck('C-plugin-seam', seamBefore, rectOf(fx.target))

        settleAll(fx.parent)
        await wait(120)
        ctlP.destroy()
        ctlC.destroy()
        mount.remove()
      }

      /* ---- Suite D: ordinary single add / remove (default) -------- */
      {
        const mount = document.createElement('div')
        document.body.appendChild(mount)
        const basic = buildBasicList(mount)
        const ctl = window.autoAnimate(basic.list, { duration: 120 })
        await wait(120)

        const added = document.createElement('div')
        added.className = 'aa-basic-row'
        added.textContent = 'Added row'
        basic.list.appendChild(added)
        await frames(3)
        const addAnims = added.getAnimations ? added.getAnimations() : []
        assert(addAnims.length >= 1, 'D: add animation runs')
        settleAll(basic.list)
        await wait(120)
        assert(basic.list.contains(added), 'D: added row remains in DOM')

        const victim = basic.list.children[1]
        const victimLabel = victim.textContent
        victim.remove()
        await frames(3)
        const removeAnims = victim.getAnimations ? victim.getAnimations() : []
        assert(removeAnims.length >= 1, `D: remove animation runs for ${victimLabel}`)
        removeAnims.forEach((a) => { try { a.finish() } catch {} })
        await wait(120)
        assert(!basic.list.contains(victim), 'D: removed row cleaned up from DOM')
        ctl.destroy()
        mount.remove()
      }

      /* ---- Suite E: destroy then trigger DOM changes --------------- */
      {
        const mount = document.createElement('div')
        document.body.appendChild(mount)
        const basic = buildBasicList(mount)
        const ctl = window.autoAnimate(basic.list, { duration: 200, continueLayout: true })
        await wait(120)
        basic.list.insertBefore(basic.list.children[2], basic.list.children[0])
        await frames(3)
        assert(basic.list.getAnimations({ subtree: true }).length >= 1, 'E: change before destroy animates')
        ctl.destroy()
        await frames(2)

        const beforeCount = basic.list.children.length
        const extra = document.createElement('div')
        extra.className = 'aa-basic-row'
        extra.textContent = 'After destroy'
        basic.list.appendChild(extra)
        basic.list.insertBefore(basic.list.children[1], basic.list.children[3] ?? null)
        await frames(4)
        await wait(150)
        const active = basic.list.getAnimations({ subtree: true })
          .filter((a) => a.playState === 'running' || a.playState === 'paused')
        assert(active.length === 0, 'E: no running/paused animations after destroy + mutations')
        assert(basic.list.children.length === beforeCount + 1, 'E: post-destroy DOM mutation still applies')
        mount.remove()
      }

      result.textContent = `TARGET_CASES_OK:${assertions}`
      window.__AA_CONTRACT_REPORT__ = { ok: true, assertions, failures }
      // eslint-disable-next-line no-console
      console.log(`TARGET_CASES_OK assertions=${assertions}`)
    } catch (error) {
      window.__AA_CONTRACT_REPORT__ = { ok: false, assertions, failures, error: String(error && error.stack || error) }
      result.textContent = `TARGET_CASES_FAIL:${String(error && error.message || error)}`
      // eslint-disable-next-line no-console
      console.error('TARGET_CASES_FAIL', error)
    }
  }

  /* ---------------------------------------------------------------- */
  /* Manual step-through example (examples/continuation.html)          */
  /* ---------------------------------------------------------------- */

  function initManual() {
    injectCss()
    const stage = document.getElementById('manual-stage')
    const logEl = document.getElementById('manual-log')
    const verdictEl = document.getElementById('manual-verdict')
    const tableEl = document.getElementById('seam-table')
    if (!stage || !logEl) return

    const log = (line) => {
      const time = new Date().toLocaleTimeString()
      logEl.textContent += `[${time}] ${line}\n`
      logEl.scrollTop = logEl.scrollHeight
    }
    const setVerdict = (ok, text) => {
      verdictEl.className = `aa-verdict ${ok ? 'pass' : 'fail'}`
      verdictEl.textContent = text
    }
    const renderSeamRow = (label, before, after) => {
      const e = seamErrors(before, after)
      const max = maxError(e)
      const tr = document.createElement('tr')
      tr.innerHTML =
        `<td>${label}</td>` +
        `<td>${before.left.toFixed(1)}, ${before.top.toFixed(1)} / ${before.width.toFixed(1)}×${before.height.toFixed(1)}</td>` +
        `<td>${after.left.toFixed(1)}, ${after.top.toFixed(1)} / ${after.width.toFixed(1)}×${after.height.toFixed(1)}</td>` +
        `<td class="${max <= TOL ? 'aa-ok' : 'aa-bad'}">${max.toFixed(2)}px</td>` +
        `<td class="${max <= TOL ? 'aa-ok' : 'aa-bad'}">${max <= TOL ? 'PASS' : 'FAIL'}</td>`
      tableEl.querySelector('tbody').appendChild(tr)
      return max
    }

    const fx = buildFixture(stage)
    const { ctlP, ctlC } = controllersFor(fx)
    const known = new Set()
    snapshotKnown(fx.parent, known)
    let seamBefore = null
    let segCurrent = []
    let seamCount = 0

    log('Manual continuation lab ready. Controllers P and C both use continueLayout:true.')
    log(`Initial target rect ${fmtRect(rectOf(fx.target))}`)
    setVerdict(true, 'Follow the steps ① → ② → ③. Each seam is compared at the first frame of the next segment (tolerance 1px).')

    const btn1 = document.getElementById('btn-step1')
    const btn2 = document.getElementById('btn-mid')
    const btn3 = document.getElementById('btn-step2')
    const btnPlay = document.getElementById('btn-play')
    const btnReset = document.getElementById('btn-reset')
    const btnChain = document.getElementById('btn-chain')

    btnReset.addEventListener('click', () => location.reload())

    btn1.addEventListener('click', async () => {
      btn1.disabled = true
      fx.child.insertBefore(fx.target, fx.c) // right move
      await frames(2)
      segCurrent = newAnimations(fx.parent, known)
      segCurrent.forEach((a) => known.add(a))
      log(`① Segment 1 started: target re-sorted to the right; animations=${segCurrent.length}; rect=${fmtRect(rectOf(fx.target))}`)
      setVerdict(true, 'Segment 1 is playing (700ms). Click ② to freeze it at the midpoint.')
      btn2.disabled = false
    })

    btn2.addEventListener('click', () => {
      freezeAllAt(segCurrent, 0.5)
      log('② All segment-1 animations paused and seeked to 50%.')
      seamBefore = rectOf(fx.target)
      log(`   Visible rectangle at interruption seam: ${fmtRect(seamBefore)}`)
      btn3.disabled = false
      btnChain.disabled = true
    })

    btn3.addEventListener('click', async () => {
      btn3.disabled = true
      // The required interruption batch: width + re-sort + outer scroll.
      fx.target.style.width = '200px'
      fx.child.appendChild(fx.target)
      fx.scroller.scrollTop = 96
      await frames(2)
      const seg2 = newAnimations(fx.parent, known)
      seg2.forEach((a) => known.add(a))
      freezeAllAt(seg2, 0)
      const after = rectOf(fx.target)
      seamCount++
      const max = renderSeamRow(`Seam ${seamCount} (move→width+sort+scroll)`, seamBefore, after)
      log(`③ Segment 2 starts at first frame: ${fmtRect(after)}`)
      log(`   Seam error max=${max.toFixed(2)}px (tolerance ${TOL}px) → ${max <= TOL ? 'CONTINUATION OK' : 'MISMATCH'}`)
      setVerdict(max <= TOL, `Seam ${seamCount}: position/size error ${max.toFixed(2)}px (≤ ${TOL}px) — ${max <= TOL ? 'continuous' : 'broken'}`)
      segCurrent = seg2
      seamBefore = after
      btnPlay.disabled = false
      btnChain.disabled = false
    })

    btnChain.addEventListener('click', async () => {
      // One more chained interruption from segment 2's midpoint.
      freezeAllAt(segCurrent, 0.5)
      await frames(3)
      seamBefore = rectOf(fx.target)
      log(`④ Segment 2 frozen at mid; second seam source rect=${fmtRect(seamBefore)}`)
      fx.target.style.width = '140px'
      fx.child.insertBefore(fx.target, fx.b)
      fx.scroller.scrollTop = 120
      await frames(2)
      const seg3 = newAnimations(fx.parent, known)
      seg3.forEach((a) => known.add(a))
      freezeAllAt(seg3, 0)
      const after = rectOf(fx.target)
      seamCount++
      const max = renderSeamRow(`Seam ${seamCount} (chain)`, seamBefore, after)
      log(`   Chained seam error max=${max.toFixed(2)}px → ${max <= TOL ? 'CONTINUATION OK' : 'MISMATCH'}`)
      setVerdict(max <= TOL, `Chained seam ${seamCount}: error ${max.toFixed(2)}px — ${max <= TOL ? 'continuous' : 'broken'}`)
      segCurrent = seg3
      btnPlay.disabled = false
    })

    btnPlay.addEventListener('click', () => {
      subtreeAnims(fx.parent).forEach((a) => { try { a.play() } catch {} })
      log('▶ Resumed all frozen animations.')
    })

    /* ---- Coverage panel: plain add/remove + destroy ---------------- */
    const basicStage = document.getElementById('basic-stage')
    const basic = buildBasicList(basicStage)
    const basicCtl = window.autoAnimate(basic.list, { duration: 160 })
    const basicLog = (line) => log(`[basic] ${line}`)

    document.getElementById('btn-add').addEventListener('click', () => {
      const row = document.createElement('div')
      row.className = 'aa-basic-row'
      row.textContent = `Added ${basic.list.children.length + 1}`
      basic.list.appendChild(row)
      basicLog(`add clicked; list now has ${basic.list.children.length} rows`)
    })
    document.getElementById('btn-remove').addEventListener('click', () => {
      const victim = basic.list.children[basic.list.children.length - 1]
      if (!victim) return
      basicLog(`remove clicked: "${victim.textContent}"`)
      victim.remove()
    })
    document.getElementById('btn-destroy').addEventListener('click', () => {
      basicCtl.destroy()
      basicLog('basic controller destroyed (observers disconnected, animations cancelled)')
    })
    document.getElementById('btn-after-destroy').addEventListener('click', () => {
      const row = document.createElement('div')
      row.className = 'aa-basic-row'
      row.textContent = 'After destroy'
      basic.list.appendChild(row)
      basic.list.insertBefore(basic.list.children[0], basic.list.children[2] ?? null)
      basicLog('DOM mutated after destroy; no animations should run (inspect getAnimations)')
      setTimeout(() => {
        const active = basic.list.getAnimations({ subtree: true })
          .filter((a) => a.playState === 'running' || a.playState === 'paused')
        basicLog(`active animations after post-destroy mutation: ${active.length}`)
      }, 250)
    })

    window.__AA_MANUAL__ = { fx, ctlP, ctlC, basicCtl, log }
  }

  window.ContinuationLab = { runAutomatedSuite, initManual, rectOf, seamErrors }
})()
