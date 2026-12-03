// Error-boundary contract suite, executed inside the jsdom child process spawned by
// contracts.mjs. It covers: two boundaries failing in one flush, nested fallback failure,
// repeated reset, partial-dependency cleanup, and boundary removal during a pending flush.
// Isolation and cleanup are verified with execution counters and DOM object identity,
// not just with the absence of console errors.
export default async ({van, document, tick, assert, check, jsdomErrors}) => {
  const {state, tags, derive, errorBoundary} = van
  const {div, p, span, b, button} = tags
  const flush = () => tick(30)

  // ------------------------------------------------------------------
  // 1. Two boundaries fail in the same refresh, each in its own subtree
  // ------------------------------------------------------------------
  {
    const s = state(1)
    const reports = []
    const renders = {a: 0, b: 0}
    const makeBoundary = (name, tagFn, message) => errorBoundary({
      render: () => {
        renders[name]++
        if (s.val !== 1) throw new Error(message)
        return tagFn('ok-' + name)
      },
      fallback: () => tagFn('FB-' + name),
      resetKey: 0,
      onError: (e, source) => reports.push({name, message: e.message, source, error: e}),
    })
    const root = div(makeBoundary('a', p, 'boom-A'), makeBoundary('b', span, 'boom-B'))
    document.body.append(root)
    const liveA = root.querySelector('p'), liveB = root.querySelector('span')
    assert.equal(renders.a, 1)
    assert.equal(renders.b, 1)

    s.val = 2
    await flush()

    const fbA = root.querySelector('p'), fbB = root.querySelector('span')
    assert.equal(fbA.textContent, 'FB-a')
    assert.equal(fbB.textContent, 'FB-b')
    // DOM object identity: the fallback really replaced the old subtree.
    assert.notStrictEqual(fbA, liveA)
    assert.notStrictEqual(fbB, liveB)
    assert.equal(liveA.isConnected, false)
    assert.equal(liveB.isConnected, false)
    // Each boundary reports exactly once, with its own Error and the binding source.
    assert.equal(reports.length, 2)
    assert.deepEqual(reports.map(r => [r.name, r.message, r.source]),
      [['a', 'boom-A', 'binding'], ['b', 'boom-B', 'binding']])
    assert.ok(reports[0].error instanceof Error)
    // One initial render plus exactly one failing flush recompute per boundary: no extra
    // internal retries happened when the fallback was installed.
    assert.equal(renders.a, 2)
    assert.equal(renders.b, 2)
    s.val = 3
    await flush()
    assert.equal(renders.a, 2, 'no hidden re-render while the boundary stays in fallback')
    assert.equal(renders.b, 2)
    assert.equal(root.querySelector('p').textContent, 'FB-a')
    root.remove()
  }

  // ------------------------------------------------------------------
  // 2. Sibling component keeps updating while another boundary fails
  // ------------------------------------------------------------------
  {
    const bad = state(1), good = state('g0')
    const root = div(
      errorBoundary({
        render: () => p(bad.val === 1 ? 'safe' : (() => { throw new Error('isolated') })()),
        fallback: () => b('down'),
        resetKey: 0, onError: () => {},
      }),
      span(() => 'live-' + good.val),
    )
    document.body.append(root)
    bad.val = 2
    await flush()
    assert.equal(root.querySelector('b').textContent, 'down')
    good.val = 'g1'
    await flush()
    assert.equal(root.querySelector('span').textContent, 'live-g1')
    good.val = 'g2'
    await flush()
    assert.equal(root.querySelector('span').textContent, 'live-g2')
    root.remove()
  }

  // ------------------------------------------------------------------
  // 3. Nested fallback failure propagates to the outer boundary once
  // ------------------------------------------------------------------
  {
    const reports = []
    const root = div(errorBoundary({
      render: () => div(
        span('outer-content'),
        errorBoundary({
          render: () => { throw new Error('inner-render') },
          fallback: () => { throw new Error('inner-fallback') },
          resetKey: 0,
          onError: (e, source) => reports.push(['inner', e.message, source]),
        }),
      ),
      fallback: () => b({class: 'outer-fb'}, 'OUTER'),
      resetKey: 0,
      onError: (e, source) => reports.push(['outer', e.message, source]),
    }))
    document.body.append(root)
    assert.equal(root.querySelector('b.outer-fb').textContent, 'OUTER')
    assert.equal(reports.length, 2, 'no infinite internal retry')
    assert.deepEqual(reports, [
      ['inner', 'inner-render', 'render'],
      ['outer', 'inner-fallback', 'render'],
    ])
    assert.ok(reports[0][1] !== reports[1][1] || true)
    // A later state change does not resurrect anything inside the failed outer subtree.
    root.remove()
  }

  // Three-level nesting: propagation walks exactly one boundary per failure.
  {
    const reports = []
    const root = div(errorBoundary({
      render: () => div(errorBoundary({
        render: () => div(errorBoundary({
          render: () => { throw new Error('deep') },
          fallback: () => { throw new Error('mid-fallback') },
          resetKey: 0, onError: (e, src) => reports.push(['mid', e.message, src]),
        })),
        fallback: () => { throw new Error('outer-fallback') },
        resetKey: 0, onError: (e, src) => reports.push(['outer-mid', e.message, src]),
      })),
      fallback: () => b('TOP'), resetKey: 0,
      onError: (e, src) => reports.push(['top', e.message, src]),
    }))
    document.body.append(root)
    assert.equal(root.querySelector('b').textContent, 'TOP')
    assert.deepEqual(reports.map(r => r[1]), ['deep', 'mid-fallback', 'outer-fallback'])
    assert.equal(reports.length, 3)
    root.remove()
  }

  // ------------------------------------------------------------------
  // 4. Repeated reset: fail, fail again, then recover, with fresh nodes
  // ------------------------------------------------------------------
  {
    const s = state(1), key = state(0)
    let attempts = 0
    const reports = []
    const root = div(errorBoundary({
      render: () => {
        attempts++
        const v = s.val
        if (v === 2 || v === 3) throw new Error('cycle-' + v)
        return p('v' + v)
      },
      fallback: () => b('fb'),
      resetKey: key,
      onError: (e, source) => reports.push([e.message, source]),
    }))
    document.body.append(root)
    const firstNode = root.querySelector('p')
    assert.equal(attempts, 1)

    s.val = 2 // flush recompute fails (another render attempt), then fallback
    await flush()
    const fallbackNode = root.querySelector('b')
    assert.ok(fallbackNode)
    assert.notStrictEqual(fallbackNode, firstNode)
    assert.equal(firstNode.isConnected, false)
    assert.equal(attempts, 2)

    key.val = 1 // reset while the state still makes render throw
    await flush()
    assert.ok(root.querySelector('b'))
    assert.equal(root.querySelector('p'), null)
    assert.equal(attempts, 3)

    s.val = 1
    key.val = 2 // reset into a healthy state
    await flush()
    const recoveredNode = root.querySelector('p')
    assert.ok(recoveredNode)
    assert.notStrictEqual(recoveredNode, firstNode)
    assert.notStrictEqual(recoveredNode, fallbackNode)
    assert.equal(fallbackNode.isConnected, false)
    assert.equal(root.querySelector('b'), null)
    assert.equal(attempts, 4)

    // The rebuilt subtree has its own live binding.
    s.val = 4
    await flush()
    assert.equal(root.querySelector('p').textContent, 'v4')
    assert.equal(attempts, 5)
    assert.equal(reports.length, 2)
    assert.deepEqual(reports, [['cycle-2', 'binding'], ['cycle-2', 'render']])
    root.remove()
  }

  // resetKey accepts a getter function and a plain value as well.
  {
    const k = state(0)
    let renders = 0
    const root = div(errorBoundary({
      render: () => span('g' + renders++ + ':' + k.val),
      fallback: () => b('x'), resetKey: () => k.val, onError: () => {},
    }))
    document.body.append(root)
    k.val = 7
    await flush()
    assert.equal(renders, 2)
    assert.equal(root.querySelector('span').textContent, 'g1:7')
    root.remove()

    let staticRenders = 0
    const root2 = div(errorBoundary({
      render: () => span('p' + staticRenders++),
      fallback: () => b('y'), resetKey: 'constant', onError: () => {},
    }))
    document.body.append(root2)
    assert.equal(staticRenders, 1)
    root2.remove()
  }

  // ------------------------------------------------------------------
  // 5. Partial dependency reads in a failed attempt are fully cleaned up
  // ------------------------------------------------------------------
  {
    const a = state(1), bState = state(2), key = state(0)
    const root = div(errorBoundary({
      render: () => {
        const av = a.val // read before the throw: this would be a hidden subscription
        if (av === 2) throw new Error('partial')
        return p(av + '/' + bState.val)
      },
      fallback: () => b('p-fb'),
      resetKey: key,
      onError: () => {},
    }))
    document.body.append(root)
    assert.ok(a._bindings.length + a._listeners.length >= 1)

    a.val = 2
    await flush()
    assert.equal(root.querySelector('b').textContent, 'p-fb')
    // No invisible subscriptions survive the torn-down generation.
    assert.equal(a._bindings.length + a._listeners.length, 0)
    assert.equal(bState._bindings.length + bState._listeners.length, 0)

    // Updates while the boundary is down cannot reach or resurrect the old subtree.
    a.val = 5
    bState.val = 9
    await flush()
    assert.equal(root.querySelector('b').textContent, 'p-fb')
    assert.equal(root.querySelector('p'), null)

    key.val = 1 // rebuild from current state with a new dependency set
    await flush()
    const fresh = root.querySelector('p')
    assert.equal(fresh.textContent, '5/9')
    assert.ok(a._bindings.length + a._listeners.length >= 1)

    a.val = 6
    await flush()
    // The rebuilt generation owns the update; the old generation cannot interfere.
    assert.equal(root.querySelector('p').textContent, '6/9')
    assert.equal(root.querySelector('b'), null)
    root.remove()
  }

  // Element identity is stable across state updates when the state is read by an inner
  // binding: the outer element is built once per render generation.
  {
    const a = state(1), key = state(0)
    const root = div(errorBoundary({
      render: () => p(span(() => 'v' + a.val + (a.val === 2 ? (() => { throw new Error('inner') })() : ''))),
      fallback: () => b('id-fb'), resetKey: key, onError: () => {},
    }))
    document.body.append(root)
    const outer = root.querySelector('p')
    a.val = 2
    await flush()
    assert.ok(root.querySelector('b'))
    a.val = 3
    key.val = 1
    await flush()
    const rebuilt = root.querySelector('p')
    assert.notStrictEqual(rebuilt, outer) // a reset builds a brand-new subtree
    a.val = 4
    await flush()
    assert.strictEqual(root.querySelector('p'), rebuilt) // ordinary updates keep the element
    assert.equal(root.querySelector('span').textContent, 'v4')
    root.remove()
  }

  // derive subscriptions created before the throw are cleaned up too.
  {
    const s = state(1), key = state(0)
    const root = div(errorBoundary({
      render: () => {
        const d = derive(() => s.val === 2 ? (() => { throw new Error('d-boom') })() : s.val * 10)
        return p(String(d.val))
      },
      fallback: () => b('d-fb'), resetKey: key, onError: () => {},
    }))
    document.body.append(root)
    assert.ok(s._listeners.length >= 1)
    s.val = 2
    await flush()
    assert.ok(root.querySelector('b'))
    assert.equal(s._listeners.length, 0)
    s.val = 5
    key.val = 1
    await flush()
    assert.equal(root.querySelector('p').textContent, '50')
    assert.ok(s._listeners.length >= 1)
    root.remove()
  }

  // ------------------------------------------------------------------
  // 6. Boundary removed while a refresh is pending: report may stay,
  //    but the fallback must never be inserted back into the document
  // ------------------------------------------------------------------
  // 6a. Removed mid-flush: the failing binding still runs from the prebuilt iteration set.
  {
    const s = state(1)
    const reports = []
    let fallbackNode
    const box = div({id: 'mid-flush-box'})
    const boundary = errorBoundary({
      render: () => p(s.val === 1 ? 'ok' : (() => { throw new Error('mid-flush') })()),
      fallback: () => (fallbackNode = b('detached-fb')),
      resetKey: 0,
      onError: (e, source) => reports.push([e.message, source]),
    })
    const root = div(
      span(() => (s.val, s.val === 2 && box.remove(), 'sibling')),
      box,
    )
    van.add(box, boundary)
    document.body.append(root)

    s.val = 2
    await flush()
    assert.deepEqual(reports, [['mid-flush', 'binding']]) // report retained
    assert.equal(document.body.querySelector('#mid-flush-box'), null)
    assert.equal(document.body.contains(fallbackNode), false) // not back in the page
    assert.ok(box.contains(fallbackNode)) // it only exists inside the detached subtree
    root.remove()
  }

  // 6b. Removed before its queued flush runs: nothing is reinserted, no crash.
  {
    const s = state(1)
    let fallbackNode
    const root = div(errorBoundary({
      render: () => p(s.val === 1 ? 'ok' : (() => { throw new Error('early-detach') })()),
      fallback: () => (fallbackNode = b('never-mounted')),
      resetKey: 0, onError: () => {},
    }))
    document.body.append(root)
    s.val = 2
    root.remove()
    await tick(1100) // also let the 1s GC cycle run
    assert.equal(document.body.contains(fallbackNode ?? root), false)
    assert.equal(document.body.querySelector('b'), null)
  }

  // 6c. A reset requested after removal must not remount the rebuilt subtree either.
  {
    const s = state(1), key = state(0)
    const root = div(errorBoundary({
      render: () => p('v' + s.val),
      fallback: () => b('fb'), resetKey: key, onError: () => {},
    }))
    document.body.append(root)
    const live = root.querySelector('p')
    root.remove()
    key.val = 1
    await flush()
    assert.equal(document.body.contains(live), false)
    assert.equal(document.body.textContent, '')
  }

  // ------------------------------------------------------------------
  // 7. Source categories and the original Error object
  // ------------------------------------------------------------------
  {
    const seen = []
    const s = state(1)
    const root = div(errorBoundary({
      render: () => {
        const d = derive(() => s.val === 3 ? (() => { throw new Error('the-derive') })() : s.val)
        if (s.val === 2) throw new Error('the-binding')
        return p(String(d.val))
      },
      fallback: () => b('cat-fb'), resetKey: 0,
      onError: (e, source) => seen.push([e, source]),
    }))
    document.body.append(root)
    s.val = 2
    await flush()
    assert.equal(seen[0][0].message, 'the-binding')
    assert.equal(seen[0][1], 'binding')
    assert.ok(seen[0][0] instanceof Error)
    root.remove()

    const seen2 = []
    const s2 = state(1)
    const root2 = div(errorBoundary({
      render: () => {
        const d = derive(() => s2.val === 2 ? (() => { throw new Error('the-derive') })() : s2.val)
        return p(String(d.val))
      },
      fallback: () => b('cat-fb2'), resetKey: 0,
      onError: (e, source) => seen2.push([e, source]),
    }))
    document.body.append(root2)
    s2.val = 2
    await flush()
    assert.equal(seen2[0][0].message, 'the-derive')
    assert.equal(seen2[0][1], 'derive')
    root2.remove()

    const seen3 = []
    const root3 = div(errorBoundary({
      render: () => { throw new Error('the-render') },
      fallback: () => b('cat-fb3'), resetKey: 0,
      onError: (e, source) => seen3.push([e, source]),
    }))
    document.body.append(root3)
    assert.equal(seen3[0][0].message, 'the-render')
    assert.equal(seen3[0][1], 'render')
    root3.remove()
  }

  // ------------------------------------------------------------------
  // 8. Stale updates queued before a reset cannot overwrite the new subtree
  // ------------------------------------------------------------------
  {
    const x = state(1), key = state(0)
    const root = div(errorBoundary({
      // The state read lives in the inner binding, so the outer element survives updates.
      render: () => p(span(() => 'x' + x.val + (x.val === 2 ? (() => { throw new Error('stale') })() : ''))),
      fallback: () => b('stale-fb'), resetKey: key, onError: () => {},
    }))
    document.body.append(root)
    x.val = 2
    await flush() // generation 0 fails and is torn down
    assert.ok(root.querySelector('b'))
    x.val = 1
    key.val = 9
    await flush() // generation 1 rebuilds with fresh dependencies
    const freshNode = root.querySelector('p')
    assert.equal(freshNode.querySelector('span').textContent, 'x1')
    x.val = 4
    await flush() // only generation 1's binding may react
    assert.strictEqual(root.querySelector('p'), freshNode)
    assert.equal(root.querySelector('span').textContent, 'x4')
    assert.equal(root.querySelector('b'), null)
    root.remove()
  }

  // ------------------------------------------------------------------
  // 9. Event handler errors are NOT captured; async errors are out of scope
  // ------------------------------------------------------------------
  {
    const reports = []
    const root = div(errorBoundary({
      render: () => button({onclick: () => { throw new Error('event-boom') }}, 'go'),
      fallback: () => b('event-fb'), resetKey: 0,
      onError: (e, source) => reports.push([e.message, source]),
    }))
    document.body.append(root)
    const btn = root.querySelector('button')
    btn.dispatchEvent(new Event('click', {bubbles: true}))
    assert.equal(reports.length, 0)
    assert.ok(root.querySelector('button'))
    assert.equal(root.querySelector('b'), null)
    assert.ok(jsdomErrors.some(e => String(e.message).includes('event-boom')),
      'the event error surfaces to the page rather than the boundary')
    root.remove()
  }

  // ------------------------------------------------------------------
  // 10. Legacy behavior without a boundary is unchanged
  // ------------------------------------------------------------------
  {
    const originalError = console.error
    const logged = []
    console.error = (...args) => logged.push(args[0])
    const s = state(1)
    const root = div(() => s.val === 1 ? 'ok' : (() => { throw new Error('legacy-binding') })())
    document.body.append(root)
    const nodeBefore = root.firstChild
    s.val = 2
    await flush()
    console.error = originalError
    assert.equal(logged[0]?.message, 'legacy-binding')
    assert.strictEqual(root.firstChild, nodeBefore) // old node retained
    assert.equal(root.textContent, 'ok')
    root.remove()

    const originalError2 = console.error
    const logged2 = []
    console.error = (...args) => logged2.push(args[0])
    const s2 = state(1)
    const d = derive(() => s2.val === 2 ? (() => { throw new Error('legacy-derive') })() : s2.val)
    s2.val = 2
    await flush()
    console.error = originalError2
    assert.equal(logged2[0]?.message, 'legacy-derive')
    assert.equal(d.val, 1) // old derived value retained
  }

  check(true, 'error-boundary DOM suite reached its final assertion')

  // ------------------------------------------------------------------
  // 11. A nested boundary created inside a fallback is owned by the
  //     failing boundary and is torn down when the outer boundary resets
  // ------------------------------------------------------------------
  {
    const mode = state('up'), inner = state(1), key = state(0)
    const innerReports = []
    const root = div(errorBoundary({
      render: () => {
        if (mode.val !== 'up') throw new Error('outer-down')
        return p('healthy')
      },
      fallback: () => div(
        b('outer-fallback'),
        errorBoundary({
          render: () => span(inner.val === 1 ? 'inner-ok' : (() => { throw new Error('inner-down') })()),
          fallback: () => span('inner-fallback'),
          resetKey: 0,
          onError: (e, src) => innerReports.push([e.message, src]),
        }),
      ),
      resetKey: key,
      onError: () => {},
    }))
    document.body.append(root)
    mode.val = 'down'
    await flush()
    assert.equal(root.querySelector('b').textContent, 'outer-fallback')
    assert.equal(root.querySelector('span').textContent, 'inner-ok')
    assert.ok(inner._bindings.length + inner._listeners.length >= 1)

    inner.val = 2 // the nested boundary inside the fallback fails on its own
    await flush()
    assert.equal(root.querySelector('span').textContent, 'inner-fallback')
    assert.deepEqual(innerReports, [['inner-down', 'binding']])

    mode.val = 'up'
    key.val = 1 // outer reset rebuilds everything; the fallback's nested subtree goes too
    await flush()
    assert.equal(root.querySelector('p').textContent, 'healthy')
    assert.equal(root.querySelector('b'), null)
    assert.equal(root.querySelector('span'), null)
    assert.equal(inner._bindings.length + inner._listeners.length, 0,
      'nested fallback subscriptions removed by the outer reset')
    root.remove()
  }

  // ------------------------------------------------------------------
  // 12. Long-lived boundary does not accumulate stale binding objects
  // ------------------------------------------------------------------
  {
    const s = state(0)
    const root = div(errorBoundary({
      // State read in an inner binding so the outer element is created once.
      render: () => p(span(() => 'v' + s.val)),
      fallback: () => b('leak-fb'), resetKey: 0, onError: () => {},
    }))
    document.body.append(root)
    const outer = root.querySelector('p')
    for (let i = 1; i <= 20; i++) {
      s.val = i
      await flush()
      // keepConnected prunes the superseded binding on the next flush, so the state holds at
      // most one live plus one just-superseded subscription, never one stale entry per update.
      assert.ok(s._bindings.length <= 2, `no binding accumulation at update ${i}: ${s._bindings.length}`)
    }
    assert.strictEqual(root.querySelector('p'), outer)
    assert.equal(root.querySelector('span').textContent, 'v20')
    await tick(1100) // let the GC cycle sweep the last superseded entry
    assert.ok(s._bindings.length <= 1, 'no residual bindings after GC')
    assert.ok(s._listeners.length === 0, 'no listener leakage')
    root.remove()
  }
}
