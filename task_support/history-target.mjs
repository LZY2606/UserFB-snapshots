// Target regression scenario for the selective history-event feature:
//   undoEvent(id): Command  and  historyEvents(state): readonly string[]
//
// Runs under `node task_support/run.mjs target`, which compiles the
// production src/history.ts and hands us the compiled module as `api`;
// ProseMirror dependencies are loaded through `load`. Every behavioral
// comparison goes through the harness-provided `check(actual, expected,
// message)` (at least a dozen real results are asserted below).
import assert from 'node:assert/strict'

const EMPTY_DOC = (schema) =>
  schema.node('doc', null, [schema.node('paragraph')])

export async function run({api, load, check, buildDir}) {
  const {EditorState, TextSelection, Plugin} = load('prosemirror-state')
  const {schema} = load('prosemirror-schema-basic')
  const {collab, sendableSteps, receiveTransaction} = load('prosemirror-collab')

  check(typeof buildDir, 'string', 'buildDir is provided by the runner')
  check(buildDir.endsWith('.task-build'), true, 'api is the freshly compiled production module')

  // ---- API surface -------------------------------------------------------
  check(typeof api.history, 'function', 'history() plugin factory still exported')
  check(typeof api.closeHistory, 'function', 'closeHistory still exported')
  check(typeof api.undo, 'function', 'undo command still exported')
  check(typeof api.redo, 'function', 'redo command still exported')
  check(typeof api.undoDepth, 'function', 'undoDepth still exported')
  check(typeof api.redoDepth, 'function', 'redoDepth still exported')
  check(typeof api.undoEvent, 'function', 'undoEvent(id) factory is exported')
  check(typeof api.historyEvents, 'function', 'historyEvents(state) is exported')
  check(typeof api.undoEvent('anything'), 'function', 'undoEvent returns a Command')

  // Small helpers. `run` invokes a command with a real dispatch callback
  // and returns the resulting state plus dispatch count.
  const runCmd = (state, command) => {
    let out = state
    let calls = 0
    const result = command(state, (tr) => { calls++; out = out.apply(tr) })
    return {state: out, result, calls}
  }
  const applyTr = (state, tr) => state.apply(tr)
  // Reach the history plugin state through the real plugin instance so
  // we can inspect the id order on the undone branch (white-box).
  const historyStateOf = (state) => {
    const plugin = state.plugins.find((p) => String(p.key).startsWith('history'))
    return plugin.getState(state)
  }

  // ======================================================================
  // 1. Headline example: a inserts abc, b appends X, a non-history R is
  //    inserted at the start. Selective undo of a yields RX; ordinary
  //    undo then removes b and yields R.
  // ======================================================================
  {
    let s = EditorState.create({schema, plugins: [api.history()], doc: EMPTY_DOC(schema)})
    s = applyTr(s, s.tr.insertText('abc', 1).setMeta('historyEventId', 'a'))
    s = applyTr(s, s.tr.insertText('X', 4).setMeta('historyEventId', 'b'))
    s = applyTr(s, s.tr.insertText('R', 1).setMeta('addToHistory', false))

    check(s.doc.textContent, 'RabcX', 'headline setup document')
    check(api.historyEvents(s), ['a', 'b'], 'historyEvents returns named ids oldest->newest')
    check(api.undoDepth(s), 2, 'undoDepth counts a and b')
    check(api.redoDepth(s), 0, 'redoDepth starts at zero')

    let dispatchCount = 0
    const command = api.undoEvent('a')
    const ok = command(s, (tr) => { dispatchCount++; s = s.apply(tr) })
    check(ok, true, 'undoEvent(a) succeeds on a done-branch event')
    check(dispatchCount, 1, 'successful selective undo dispatches exactly once')
    check(s.doc.textContent, 'RX', 'selective undo of a keeps later b and non-history R')
    check(api.historyEvents(s), ['b'], 'a leaves done; b stays with its order')
    check(api.undoDepth(s), 1, 'undoDepth is now one (b)')
    check(api.redoDepth(s), 1, 'selective undo becomes one redo item')
    check(historyStateOf(s).undone.eventIds(), ['a'], 'event id follows a across done->undone')

    let r = runCmd(s, api.undo)
    check(r.result, true, 'ordinary undo still works after selective undo')
    check(r.calls, 1, 'ordinary undo dispatches once')
    s = r.state
    check(s.doc.textContent, 'R', 'ordinary undo removes b; non-history R retained')
    check(api.historyEvents(s), [], 'no named events remain in done')
    check(api.redoDepth(s), 2, 'redo stack holds a then b')
    check(historyStateOf(s).undone.eventIds(), ['a', 'b'], 'undone id order is a,b')

    r = runCmd(s, api.redo); s = r.state
    check(s.doc.textContent, 'RX', 'ordinary redo restores b')
    check(api.redoDepth(s), 1, 'one redo item remains (a)')
    check(api.historyEvents(s), ['b'], 'b is back in done')

    r = runCmd(s, api.redo); s = r.state
    check(s.doc.textContent, 'RabcX', 'ordinary redo restores the selectively undone a')
    check(api.redoDepth(s), 0, 'redo stack exhausted')
    check(api.historyEvents(s), ['b', 'a'], 'ids survive the full done/undone round trip')

    r = runCmd(s, api.undo); s = r.state
    check(s.doc.textContent, 'RX', 'ordinary undo/redo still往返 after selective cycle (undo)')
    r = runCmd(s, api.redo); s = r.state
    check(s.doc.textContent, 'RabcX', 'ordinary undo/redo still往返 after selective cycle (redo)')
  }

  // ======================================================================
  // 2. Grouping rules: same id consecutive -> one event; different ids
  //    separate; id-less transactions are isolated from named groups.
  // ======================================================================
  {
    let g = EditorState.create({schema, plugins: [api.history({newGroupDelay: 100000})], doc: EMPTY_DOC(schema)})
    g = applyTr(g, g.tr.insertText('ab', 1).setMeta('historyEventId', 'g1'))
    g = applyTr(g, g.tr.insertText('cd', 3).setMeta('historyEventId', 'g1'))
    check(api.historyEvents(g), ['g1'], 'consecutive same-id transactions merge into one event')
    check(api.undoDepth(g), 1, 'merged same-id group is a single undo level')

    g = applyTr(g, g.tr.insertText('Z', 5).setMeta('historyEventId', 'g2'))
    check(api.historyEvents(g), ['g1', 'g2'], 'different ids form separate events')

    g = applyTr(g, g.tr.insertText('q', 6))
    check(api.undoDepth(g), 3, 'id-less adjacent edit does not join the named event')
    check(api.historyEvents(g), ['g1', 'g2'], 'anonymous event carries no id')
    check(g.doc.textContent, 'abcdZq', 'grouping section document')

    const beforeThrow = g.doc.textContent
    const eventsBeforeThrow = api.historyEvents(g)
    assert.throws(() => {
      g.apply(g.tr.insertText('!', 1).setMeta('historyEventId', 'g1'))
    }, /already been used/, 'reusing an ended id throws')
    check(g.doc.textContent, beforeThrow, 'thrown duplicate-id update leaves document untouched')
    check(api.historyEvents(g), eventsBeforeThrow, 'thrown duplicate-id update leaves history untouched')

    assert.throws(() => {
      g.apply(g.tr.insertText('!', 1).setMeta('historyEventId', 'g2'))
    }, /already been used/, 'id ended by an intervening anonymous event cannot be reused')

    g = applyTr(g, g.tr.insertText('W', 1).setMeta('historyEventId', 'g3'))
    check(api.historyEvents(g), ['g1', 'g2', 'g3'], 'a fresh id is accepted after rejected reuse')

    // The merged g1 event covers both its consecutive inserts ("ab"+"cd");
    // mapped through the later g2/Z, anonymous q and g3/W edits it
    // removes exactly "abcd", leaving W (g3), Z (g2) and q (anonymous).
    const r = runCmd(g, api.undoEvent('g1'))
    check(r.result, true, 'undoEvent on merged id succeeds')
    g = r.state
    check(g.doc.textContent, 'WZq', 'undoing merged g1 removes both its consecutive inserts')
    check(api.historyEvents(g), ['g2', 'g3'], 'merged g1 removed; later ids keep order')
  }

  // ======================================================================
  // 3. closeHistory still ends a named event; its id cannot be reused.
  // ======================================================================
  {
    let c = EditorState.create({schema, plugins: [api.history()], doc: EMPTY_DOC(schema)})
    c = applyTr(c, c.tr.insertText('abc', 1).setMeta('historyEventId', 'c1'))
    c = applyTr(c, api.closeHistory(c.tr))
    check(api.historyEvents(c), ['c1'], 'closeHistory does not remove the event')
    assert.throws(() => {
      c.apply(c.tr.insertText('d', 4).setMeta('historyEventId', 'c1'))
    }, /already been used/, 'id reuse after closeHistory throws')
    check(c.doc.textContent, 'abc', 'close + rejected reuse cannot partially update')

    let c2 = EditorState.create({schema, plugins: [api.history()], doc: EMPTY_DOC(schema)})
    c2 = applyTr(c2, api.closeHistory(c2.tr).insertText('x', 1).setMeta('historyEventId', 'cx'))
    check(api.historyEvents(c2), ['cx'], 'close meta on the same transaction as a new id still starts that event')
    c2 = applyTr(c2, api.closeHistory(c2.tr))
    assert.throws(() => {
      c2.apply(c2.tr.insertText('y', 2).setMeta('historyEventId', 'cx'))
    }, /already been used/, 'closeHistory ends the id grouping')
  }

  // ======================================================================
  // 4. Unknown / already-undone / evicted ids return false and do not
  //    dispatch.
  // ======================================================================
  {
    let f = EditorState.create({schema, plugins: [api.history()], doc: EMPTY_DOC(schema)})
    f = applyTr(f, f.tr.insertText('abc', 1).setMeta('historyEventId', 'f1'))

    let calls = 0
    check(api.undoEvent('missing')(f, () => { calls++ }), false, 'unknown id returns false')
    check(calls, 0, 'unknown id dispatches nothing')
    check(api.undoEvent('f1')(f), true, 'query-mode command (no dispatch) reports a live id')

    let r = runCmd(f, api.undo)
    f = r.state
    check(f.doc.textContent, '', 'ordinary undo moves f1 to undone')
    calls = 0
    check(api.undoEvent('f1')(f, () => { calls++ }), false, 'already undone id returns false')
    check(calls, 0, 'already undone id dispatches nothing')
    check(api.undoEvent('f1')(f), false, 'query mode also reports an undone id as unavailable')
  }

  // ======================================================================
  // 5. Selection: the target event's saved bookmark is mapped through the
  //    current coordinate chain and resolved in the result document.
  // ======================================================================
  {
    let sel = EditorState.create({schema, plugins: [api.history()], doc: EMPTY_DOC(schema)})
    sel = applyTr(sel, sel.tr.setSelection(TextSelection.create(sel.doc, 1)))
    sel = applyTr(sel, sel.tr.insertText('abc', 1).setMeta('historyEventId', 's1'))
    sel = applyTr(sel, sel.tr.insertText('X', 4).setMeta('historyEventId', 's2'))
    sel = applyTr(sel, sel.tr.insertText('R', 1).setMeta('addToHistory', false))
    check(sel.doc.textContent, 'RabcX', 'selection section setup')

    const r = runCmd(sel, api.undoEvent('s1'))
    sel = r.state
    check(sel.doc.textContent, 'RX', 'selection section document after selective undo')
    check(sel.selection.constructor.name, 'TextSelection', 'restored selection is a resolved TextSelection')
    check(sel.selection.empty, true, 'saved cursor bookmark resolves to an empty selection')
    check(sel.selection.head, 3, 'bookmark mapped through later b/R maps and the undo chain -> head 3 in RX')
    check(sel.selection.anchor, 3, 'cursor anchor equals head')

    const r2 = runCmd(sel, api.redo)
    sel = r2.state
    check(sel.doc.textContent, 'RabcX', 'redo after selection check restores document')
    check(sel.selection.constructor.name, 'TextSelection', 'redo selection is a TextSelection')
    check(sel.selection.head, 6, 'redo resolves the carried bookmark in the restored document')
  }

  // ======================================================================
  // 6. Cross-event ReplaceStep and mark steps: selective undo of an
  //    earlier replace maps through a later mark event; ordinary
  //    undo/redo keep working afterwards.
  // ======================================================================
  {
    let m = EditorState.create({schema, plugins: [api.history()], doc: EMPTY_DOC(schema)})
    m = applyTr(m, m.tr.insertText('hello', 1))
    m = applyTr(m, api.closeHistory(m.tr))
    m = applyTr(m, m.tr.replaceWith(1, 6, schema.text('HELLO')).setMeta('historyEventId', 'm1'))
    m = applyTr(m, m.tr.addMark(1, 6, schema.marks.em.create()).setMeta('historyEventId', 'm2'))

    check(m.doc.textContent, 'HELLO', 'replace+mark setup document')
    check(m.doc.resolve(2).marks().some((mk) => mk.type.name === 'em'), true, 'later em mark is applied')
    check(api.historyEvents(m), ['m1', 'm2'], 'replace and mark events have distinct ordered ids')

    let r = runCmd(m, api.undoEvent('m1'))
    m = r.state
    check(r.result, true, 'selective undo of cross-event replace succeeds')
    check(m.doc.textContent, 'hello', 'earlier ReplaceStep is reverted in current coordinates')
    check(api.historyEvents(m), ['m2'], 'later mark event remains in done')
    check(m.doc.resolve(2).marks().some((mk) => mk.type.name === 'em'), false,
          'mark that only decorated the reverted content is removed with its lost anchor')

    r = runCmd(m, api.redo); m = r.state
    check(m.doc.textContent, 'HELLO', 'redo restores the replaced text')
    check(m.doc.resolve(2).marks().some((mk) => mk.type.name === 'em'), true, 'redo restores the marked content')
    check(api.historyEvents(m), ['m2', 'm1'], 'redone event is a normal redo item at the tail')

    r = runCmd(m, api.undo); m = r.state
    check(m.doc.textContent, 'hello', 'ordinary undo of redone m1 works')
    r = runCmd(m, api.undo); m = r.state
    check(m.doc.textContent, 'hello', 'ordinary undo of the mark event stays coherent')
    check(api.historyEvents(m), [], 'all named events consumed')
    r = runCmd(m, api.undo); m = r.state
    check(m.doc.textContent, '', 'ordinary undo reaches the anonymous base event')
  }

  // ======================================================================
  // 7. A newer deletion can map every inverse step of a named event to
  //    empty. The event is still consumed and becomes a redoable empty
  //    event carrying its id.
  // ======================================================================
  {
    let e = EditorState.create({schema, plugins: [api.history()], doc: EMPTY_DOC(schema)})
    e = applyTr(e, e.tr.insertText('0123456789', 1))
    e = applyTr(e, api.closeHistory(e.tr))
    e = applyTr(e, e.tr.insertText('ABC', 5).setMeta('historyEventId', 'e1'))
    check(e.doc.textContent, '0123ABC456789', 'empty-event setup')
    // Delete [4,10) = "3ABC45": a span wider than e1's inserted ABC, so
    // mapping e1's inverse through this delete yields null endpoints.
    e = applyTr(e, e.tr.delete(4, 10).setMeta('historyEventId', 'e2'))
    check(e.doc.textContent, '0126789', 'newer wide deletion applied')
    check(api.historyEvents(e), ['e1', 'e2'], 'ids before the empty selective undo')

    let calls = 0
    const ok = api.undoEvent('e1')(e, (tr) => { calls++; e = e.apply(tr) })
    check(ok, true, 'empty-mapped event still reports success')
    check(calls, 1, 'empty selective undo still dispatches once')
    check(e.doc.textContent, '0126789', 'document unchanged when all inverse steps mapped away')
    check(api.historyEvents(e), ['e2'], 'empty event is consumed from done')
    check(api.undoDepth(e), 2, 'done count is anonymous base plus e2')
    check(api.redoDepth(e), 1, 'consumed event is a redoable empty event')
    check(historyStateOf(e).undone.eventIds(), ['e1'], 'empty event keeps its id in undone')

    let r = runCmd(e, api.redo)
    e = r.state
    check(e.doc.textContent, '0126789', 'redo of empty event changes nothing')
    check(api.redoDepth(e), 0, 'empty redo consumed')
    check(api.historyEvents(e), ['e2', 'e1'], 'empty event returns to done with its id')

    r = runCmd(e, api.undoEvent('e1'))
    e = r.state
    check(r.result, true, 'an empty done event can be selectively undone again')
    check(api.historyEvents(e), ['e2'], 'second selective undo consumes the empty event')
    check(api.redoDepth(e), 1, 'it remains redoable')
  }

  // ======================================================================
  // 8. Compression must not migrate or lose ids.
  // ======================================================================
  {
    const compressor = api.history()
    let z = EditorState.create({schema, plugins: [compressor], doc: EMPTY_DOC(schema)})
    z = applyTr(z, z.tr.insertText('a', 1).setMeta('historyEventId', 'z1'))
    z = applyTr(z, z.tr.insertText('b', 2).setMeta('historyEventId', 'z2'))
    z = applyTr(z, z.tr.insertText('c', 3).setMeta('historyEventId', 'z3'))
    for (let i = 0; i < 6; i++)
      z = applyTr(z, z.tr.insertText('.', z.doc.content.size - 1).setMeta('addToHistory', false))
    check(z.doc.textContent, 'abc......', 'compression setup with map-only items')

    compressor.getState(z).done = compressor.getState(z).done.compress()
    check(api.historyEvents(z), ['z1', 'z2', 'z3'], 'ids survive history compression in order')
    check(api.undoDepth(z), 3, 'event count survives compression')

    let r = runCmd(z, api.undoEvent('z2'))
    z = r.state
    check(r.result, true, 'selective undo works on a compressed branch')
    check(z.doc.textContent, 'ac......', 'compressed-branch selective undo removes z2 only')
    check(api.historyEvents(z), ['z1', 'z3'], 'compressed ids are not migrated to other events')

    r = runCmd(z, api.redo); z = r.state
    check(z.doc.textContent, 'abc......', 'redo after compressed selective undo restores')
    check(api.historyEvents(z), ['z1', 'z3', 'z2'], 'id order after compressed round trip')
  }

  // ======================================================================
  // 9. Depth eviction removes oldest events; their ids leave
  //    historyEvents, undoEvent reports false without dispatch, and the
  //    id can never be reused.
  // ======================================================================
  {
    let d = EditorState.create({schema, plugins: [api.history({depth: 2})], doc: EMPTY_DOC(schema)})
    for (let i = 1; i <= 30; i++) {
      const ch = String.fromCharCode(97 + (i % 26))
      d = applyTr(d, d.tr.insertText(ch, d.doc.content.size - 1).setMeta('historyEventId', 'd' + i))
    }
    const ids = api.historyEvents(d)
    check(ids[0], 'd22', 'depth cutting retains from d22')
    check(ids[ids.length - 1], 'd30', 'newest d30 retained')
    check(ids.length, 9, 'the depth window keeps d22..d30')
    check(ids.includes('d1'), false, 'evicted d1 is absent from historyEvents')

    let calls = 0
    check(api.undoEvent('d1')(d, () => { calls++ }), false, 'depth-evicted id is not undoable')
    check(calls, 0, 'evicted id dispatches nothing')

    assert.throws(() => {
      d.apply(d.tr.insertText('z', 1).setMeta('historyEventId', 'd1'))
    }, /already been used/, 'evicted id stays reserved for the plugin lifetime')
    check(api.historyEvents(d), ids, 'rejected reuse after eviction changes nothing')

    const oldest = ids[0]
    const r = runCmd(d, api.undoEvent(oldest))
    check(r.result, true, 'oldest retained id is selectively undoable')
    d = r.state
    check(api.historyEvents(d).includes(oldest), false, 'selective undo removes the oldest retained id')
  }

  // ======================================================================
  // 10. Real two-client collaboration with prosemirror-collab: named
  //     events ride the production history while sendableSteps /
  //     receiveTransaction drive the historyPreserveItems + mirrored
  //     rebased path. Assert documents, id order, depths, selection and
  //     pending sendable steps on both clients.
  // ======================================================================
  {
    const baseDoc = () => schema.node('doc', null, [schema.node('paragraph', null, [schema.text('abcd')])])
    const makeClient = (clientID) => EditorState.create({
      schema, doc: baseDoc(),
      plugins: [api.history(), collab({clientID})] // collab sets historyPreserveItems: true
    })
    let A = makeClient('A')
    let B = makeClient('B')

    A = applyTr(A, A.tr.insertText('L', 2).setMeta('historyEventId', 'ca'))
    B = applyTr(B, B.tr.insertText('R', 4).setMeta('historyEventId', 'cb'))
    check(A.doc.textContent, 'aLbcd', 'client A local named edit')
    check(B.doc.textContent, 'abcRd', 'client B local named edit')
    check(api.historyEvents(A), ['ca'], 'A id order before sync')
    check(api.historyEvents(B), ['cb'], 'B id order before sync')
    check(api.undoDepth(A), 1, 'A undoDepth before sync')
    check(api.redoDepth(A), 0, 'A redoDepth before sync')

    const sendA = sendableSteps(A)
    const sendB = sendableSteps(B)
    check(sendA && sendA.steps.length, 1, 'A has one pending sendable step')
    check(sendB && sendB.steps.length, 1, 'B has one pending sendable step')
    check(sendA.clientID, 'A', 'sendableSteps carries A client id')
    check(sendB.clientID, 'B', 'sendableSteps carries B client id')

    // Exchange steps through the real collab receive path; both local
    // unconfirmed named events are rebased over the remote steps with
    // mirror mappings.
    A = applyTr(A, receiveTransaction(A, sendB.steps, sendB.steps.map(() => sendB.clientID)))
    B = applyTr(B, receiveTransaction(B, sendA.steps, sendA.steps.map(() => sendA.clientID)))
    check(A.doc.textContent, 'aLbcRd', 'A document after rebasing ca over cb')
    check(B.doc.textContent, 'aLbcRd', 'B document after rebasing cb over ca')
    check(api.historyEvents(A), ['ca'], 'A named id survives the mirrored rebased transaction')
    check(api.historyEvents(B), ['cb'], 'B named id survives the mirrored rebased transaction')
    check(api.undoDepth(A), 1, 'A depth unchanged by rebase')
    check(api.undoDepth(B), 1, 'B depth unchanged by rebase')
    check(sendableSteps(A).steps.length, 1, 'A rebased local step remains pending')
    check(sendableSteps(B).steps.length, 1, 'B rebased local step remains pending')

    A = applyTr(A, A.tr.setSelection(TextSelection.create(A.doc, 3)))
    check(A.selection.head, 3, 'A selection set before selective undo')
    const rA = runCmd(A, api.undoEvent('ca'))
    A = rA.state
    check(rA.calls, 1, 'A selective undo dispatches once through collab-enabled state')
    check(A.doc.textContent, 'abcRd', 'A selective undo of ca keeps remote cb effect R')
    check(api.historyEvents(A), [], 'A done has no named events after selective undo')
    check(api.redoDepth(A), 1, 'A selective undo is redoable')
    check(A.selection.constructor.name, 'TextSelection', 'A selection resolved from the event bookmark')
    check(A.selection.head >= 1 && A.selection.head <= A.doc.content.size, true, 'A restored selection is in document range')
    check(sendableSteps(A).steps.length, 2, 'A pending steps = rebased ca plus the selective undo step')

    const rB = runCmd(B, api.undoEvent('cb'))
    B = rB.state
    check(B.doc.textContent, 'aLbcd', 'B selective undo of cb keeps remote ca effect L')
    check(api.historyEvents(B), [], 'B done has no named events after selective undo')
    check(api.redoDepth(B), 1, 'B selective undo is redoable')
    check(sendableSteps(B).steps.length, 2, 'B pending steps = rebased cb plus the selective undo step')

    let rr = runCmd(A, api.redo); A = rr.state
    check(A.doc.textContent, 'aLbcRd', 'A redo restores ca after collab selective undo')
    rr = runCmd(B, api.redo); B = rr.state
    check(B.doc.textContent, 'aLbcRd', 'B redo restores cb after collab selective undo')
    check(sendableSteps(A).steps.length, 3, 'A redo adds another outgoing step')
    check(sendableSteps(B).steps.length, 3, 'B redo adds another outgoing step')
  }

  // ======================================================================
  // 11. Explicit historyPreserveItems plugin (the same flag collab sets)
  //     together with a non-history map-only transaction and selective
  //     undo/redo.
  // ======================================================================
  {
    let p = EditorState.create({
      schema,
      plugins: [api.history(), new Plugin({historyPreserveItems: true})]
    })
    p = applyTr(p, p.tr.insertText('one', 1).setMeta('historyEventId', 'p1'))
    p = applyTr(p, p.tr.insertText('!', 4).setMeta('addToHistory', false))
    p = applyTr(p, p.tr.insertText('two', 5).setMeta('historyEventId', 'p2'))
    check(p.doc.textContent, 'one!two', 'preserve-items setup')
    check(api.historyEvents(p), ['p1', 'p2'], 'ids ordered in preserve-items mode')

    let r = runCmd(p, api.undoEvent('p1'))
    p = r.state
    check(r.result, true, 'selective undo in preserve-items mode succeeds')
    check(p.doc.textContent, '!two', 'preserve-items selective undo removes p1, keeps map-only and p2')
    check(api.historyEvents(p), ['p2'], 'p2 remains after preserve-items selective undo')

    r = runCmd(p, api.redo); p = r.state
    check(p.doc.textContent, 'one!two', 'preserve-items redo restores p1')
    check(api.historyEvents(p), ['p2', 'p1'], 'id round trip in preserve-items mode')
  }

  console.log('HISTORY_TARGET_SCENARIO complete; checks counted by runner')
}
