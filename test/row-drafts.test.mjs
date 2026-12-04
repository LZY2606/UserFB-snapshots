import test from 'node:test'
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { fileURLToPath } from 'node:url'
import { createDOM } from '../task_support/dom.mjs'

/* Shared Happy DOM environment (same harness conventions as task_support/baseline.mjs).
   core.js touches `document` at module-eval time (theme.js), so it must be
   dynamically imported only after the DOM globals are installed. */
const window = createDOM('<div id="editor"></div>')
for (const key of ['requestAnimationFrame', 'cancelAnimationFrame', 'DOMParser', 'MutationObserver']) {
  globalThis[key] = typeof window[key] === 'function' && key.endsWith('AnimationFrame')
    ? window[key].bind(window)
    : window[key]
}
const { JSONEditor } = await import('../src/core.js')

const tick = (ms = 40) => new Promise(resolve => setTimeout(resolve, ms))
const click = element => element.dispatchEvent(new window.MouseEvent('click', { bubbles: true, cancelable: true }))

function simpleSchema (preserve = true) {
  return {
    type: 'array',
    options: { enable_array_copy: true, ...(preserve ? { preserve_row_drafts: true } : {}) },
    items: {
      type: 'object',
      properties: {
        enabled: { type: 'boolean', title: 'Enabled', format: 'checkbox', default: true },
        choice: {
          title: 'Choice',
          oneOf: [
            { title: 'Label', type: 'string' },
            { title: 'Detail', type: 'object', properties: { memo: { type: 'string', title: 'Memo' } } }
          ]
        }
      }
    }
  }
}

function richSchema () {
  return {
    type: 'array',
    options: { enable_array_copy: true, preserve_row_drafts: true },
    items: {
      type: 'object',
      properties: {
        name: { type: 'string', title: 'Name', default: '' },
        enabled: { type: 'boolean', title: 'Enabled', format: 'checkbox', default: true },
        choice: {
          title: 'Choice',
          oneOf: [
            { title: 'Label', type: 'string' },
            {
              title: 'Detail',
              type: 'object',
              properties: {
                memo: { type: 'string', title: 'Memo' },
                box: { type: 'object', properties: { code: { type: 'string', title: 'Box code' } } },
                tags: {
                  type: 'array',
                  options: { enable_array_copy: true },
                  items: {
                    type: 'object',
                    properties: {
                      label: { type: 'string', title: 'Tag label' },
                      kind: {
                        title: 'Tag kind',
                        oneOf: [
                          { title: 'Text', type: 'string' },
                          { title: 'Code', type: 'object', properties: { value: { type: 'string', title: 'Code value' } } }
                        ]
                      }
                    }
                  }
                }
              }
            }
          ]
        }
      }
    }
  }
}

function dependencySchema () {
  return {
    type: 'array',
    options: { preserve_row_drafts: true },
    items: {
      type: 'object',
      properties: {
        enabled: { type: 'boolean', title: 'Enabled', format: 'checkbox', default: true },
        choice: {
          title: 'Choice',
          oneOf: [
            { title: 'Label', type: 'string' },
            {
              title: 'Detail',
              type: 'object',
              properties: {
                flag: { type: 'boolean', title: 'Flag', format: 'checkbox', default: true },
                memo: { type: 'string', title: 'Memo', options: { dependencies: { flag: true } } },
                tags: {
                  type: 'array',
                  items: {
                    type: 'object',
                    properties: {
                      label: { type: 'string' },
                      kind: {
                        oneOf: [
                          { title: 'Text', type: 'string' },
                          { title: 'Code', type: 'object', properties: { value: { type: 'string' } } }
                        ]
                      }
                    }
                  }
                }
              }
            }
          ],
          /* Relative dependency on the row sibling `enabled`; the resolved
             path contains the current array index and must follow the row. */
          options: { dependencies: { enabled: true } }
        }
      }
    }
  }
}

function absoluteDependencySchema () {
  return {
    type: 'array',
    options: { preserve_row_drafts: true },
    items: {
      type: 'object',
      properties: {
        enabled: { type: 'boolean', title: 'Enabled', format: 'checkbox', default: true },
        note: {
          type: 'string',
          title: 'Absolute note',
          options: { dependencies: { 'root.0.enabled': true } }
        }
      }
    }
  }
}

async function mount (schema, startval, options = {}) {
  const el = window.document.createElement('div')
  window.document.body.appendChild(el)
  const editor = new JSONEditor(el, {
    schema,
    keep_oneof_values: false,
    show_errors: 'always',
    prompt_before_delete: false,
    ...(startval === undefined ? {} : { startval }),
    ...options
  })
  await editor.promise
  await tick()
  return { editor, el }
}

const choiceAt = (array, i) => array.rows[i].editors.choice
const detailAt = (array, i) => choiceAt(array, i).editors[1]
const memoAt = (array, i) => detailAt(array, i).editors.memo

function seedSimpleDraft (array, i, draft) {
  const choice = choiceAt(array, i)
  choice.switchEditor(1)
  choice.editors[1].editors.memo.setValue(draft)
  choice.switchEditor(0)
  return choice
}

function liveInputValues (editor) {
  return Array.from(editor.element.querySelectorAll('input,textarea,select')).map(input => input.value)
}

test('move migrates row identity: equal active values but distinct hidden drafts follow the row', async t => {
  const { editor } = await mount(simpleSchema(true), [
    { enabled: true, choice: 'same' },
    { enabled: true, choice: 'same' }
  ])
  t.after(() => editor.destroy())
  const array = editor.root

  seedSimpleDraft(array, 0, 'draft-A')
  const rowB = array.rows[1]
  seedSimpleDraft(array, 1, 'draft-B')

  const moveEvents = []
  editor.on('moveRow', row => moveEvents.push(row))

  /* Two rows with identical active business values; the hidden drafts are
     the identity marker. Move the second row up via its real button. */
  click(array.rows[1].moveup_button)

  assert.equal(array.rows[0], rowB, 'the moved row instance becomes index 0')
  assert.equal(moveEvents.length, 1)
  assert.equal(moveEvents[0], array.rows[0], 'moveRow passes the moved editor at its final position')
  assert.equal(moveEvents[0].path, 'root.0')

  assert.equal(memoAt(array, 0).value, 'draft-B', 'hidden draft travels with the moved row')
  assert.equal(memoAt(array, 1).value, 'draft-A', 'the displaced row keeps its own draft')

  assert.equal(array.rows[0].path, 'root.0')
  assert.equal(array.rows[1].path, 'root.1')
  assert.equal(editor.getEditor('root.0'), array.rows[0])
  assert.equal(editor.getEditor('root.1'), array.rows[1])
  assert.equal(editor.getEditor('root.0.enabled'), array.rows[0].editors.enabled)
  assert.equal(array.rows[0].editors.enabled.input.getAttribute('name'), 'root[0][enabled]')
  assert.equal(array.rows[1].editors.enabled.input.getAttribute('name'), 'root[1][enabled]')
  assert.equal(choiceAt(array, 0).editors[0].input.getAttribute('name'), 'root[0][choice]')

  /* getValue() still emits only the active branch payload. */
  assert.deepEqual(editor.getValue(), [
    { enabled: true, choice: 'same' },
    { enabled: true, choice: 'same' }
  ])
  const json = JSON.stringify(editor.getValue())
  assert.ok(!json.includes('draft-A') && !json.includes('draft-B'))

  /* Repeated move back: the originally-first row had no move-up button at
     creation; the index sync creates one for its new position and the same
     transformation rule moves the whole subtree back. */
  assert.ok(array.rows[1].moveup_button, 'move-up control exists for the row now at index 1')
  click(array.rows[1].moveup_button)
  assert.equal(memoAt(array, 0).value, 'draft-A')
  assert.equal(memoAt(array, 1).value, 'draft-B')
  assert.equal(moveEvents.length, 2)
  assert.equal(moveEvents[1], array.rows[0])
  assert.equal(editor.getEditor('root.0'), array.rows[0])
  assert.equal(editor.getEditor('root.1'), array.rows[1])
})

test('nested objects, arrays and oneOf drafts migrate with the row; copies are fully independent', async t => {
  const { editor } = await mount(richSchema(), [
    { name: 'actor', enabled: true, choice: 'same' },
    { name: 'other', enabled: true, choice: 'same' }
  ])
  t.after(() => editor.destroy())
  const array = editor.root

  const actor = array.rows[0]
  const actorChoice = actor.editors.choice
  actorChoice.switchEditor(1)
  const actorDetail = actorChoice.editors[1]
  actorDetail.editors.memo.setValue('nested-memo-A')
  actorDetail.editors.box.editors.code.setValue('box-code-A')

  const tags = actorDetail.editors.tags
  click(tags.add_row_button)
  const tagRow = tags.rows[0]
  tagRow.editors.label.setValue('tag-label-A')
  const tagKind = tagRow.editors.kind
  tagKind.switchEditor(1)
  tagKind.editors[1].editors.value.setValue('nested-code-A')
  tagKind.switchEditor(0)
  /* Leave the outer oneOf on the Detail branch so branch selection itself
     is part of the migrated state. */

  seedSimpleDraft(array, 1, 'draft-B')

  const moveEvents = []
  editor.on('moveRow', row => moveEvents.push(row))
  click(actor.movedown_button)

  assert.equal(array.rows[1], actor, 'actor moved to the final index 1')
  assert.equal(moveEvents[0], actor)
  assert.equal(actor.path, 'root.1')
  assert.equal(actorChoice.type, 1, 'active oneOf branch selection travels with the row')
  assert.equal(actorDetail.editors.memo.value, 'nested-memo-A')
  assert.equal(actorDetail.editors.box.editors.code.value, 'box-code-A')
  assert.equal(tags.path, 'root.1.choice.tags', 'descendant array path follows the row index')
  assert.equal(tags.rows[0].path, 'root.1.choice.tags.0')
  assert.equal(tagRow.editors.label.value, 'tag-label-A')
  assert.equal(tagKind.editors[1].editors.value.value, 'nested-code-A', 'hidden nested oneOf draft travels')
  assert.equal(editor.getEditor('root.1'), actor)
  assert.equal(editor.getEditor('root.1.choice'), actorChoice)
  assert.equal(actor.editors.enabled.input.getAttribute('name'), 'root[1][enabled]')

  /* Active business JSON contains the active Detail data but never the
     dormant nested Code-branch draft or the other row's hidden draft. */
  const valueAfterMove = editor.getValue()
  assert.equal(valueAfterMove[1].name, 'actor')
  assert.equal(valueAfterMove[1].choice.memo, 'nested-memo-A')
  assert.equal(valueAfterMove[1].choice.box.code, 'box-code-A')
  assert.equal(valueAfterMove[1].choice.tags[0].label, 'tag-label-A')
  assert.ok(!JSON.stringify(valueAfterMove).includes('nested-code-A'))
  assert.ok(!JSON.stringify(valueAfterMove).includes('draft-B'))
  assert.equal(editor.validate(editor.getValue()).length, 0)

  /* Copy the moved actor through the real copy button. */
  const copyEvents = []
  editor.on('copyRow', row => copyEvents.push(row))
  click(array.rows[1].copy_button)

  assert.equal(array.rows.length, 3)
  const copyRow = array.rows[2]
  assert.equal(copyEvents.length, 1)
  assert.equal(copyEvents[0], copyRow, 'copyRow passes the new copy editor at its final position')
  assert.equal(copyRow.path, 'root.2')
  assert.notEqual(copyRow, actor)

  const copyChoice = copyRow.editors.choice
  assert.equal(copyChoice.type, 1, 'copy restores the recorded active branch')
  const copyDetail = copyChoice.editors[1]
  assert.notEqual(copyDetail, actorDetail)
  assert.equal(copyDetail.editors.memo.value, 'nested-memo-A')
  assert.equal(copyDetail.editors.box.editors.code.value, 'box-code-A')
  const copyTags = copyDetail.editors.tags
  assert.equal(copyTags.rows.length, 1)
  const copyTagRow = copyTags.rows[0]
  assert.notEqual(copyTagRow, tagRow)
  assert.equal(copyTagRow.editors.label.value, 'tag-label-A')
  const copyTagKind = copyTagRow.editors.kind
  assert.equal(copyTagKind.editors[1].editors.value.value, 'nested-code-A')
  assert.notEqual(copyTagKind, tagKind)

  /* Mutate the copy in both the outer and nested hidden branches. */
  copyDetail.editors.memo.setValue('copy-memo-changed')
  copyTagKind.editors[1].editors.value.setValue('code-copy-changed')
  assert.equal(actorDetail.editors.memo.value, 'nested-memo-A', 'source row unaffected by copy edit')
  assert.equal(tagKind.editors[1].editors.value.value, 'nested-code-A')

  /* Mutate the source; the copy must not follow. */
  actorDetail.editors.memo.setValue('actor-memo-changed')
  tagKind.editors[1].editors.value.setValue('code-actor-changed')
  assert.equal(copyDetail.editors.memo.value, 'copy-memo-changed')
  assert.equal(copyTagKind.editors[1].editors.value.value, 'code-copy-changed')
})

test('delete hard-removes drafts and re-adding the slot uses schema defaults; deleteRow keeps its value argument', async t => {
  const { editor } = await mount(simpleSchema(true), [
    { enabled: true, choice: 'same' },
    { enabled: true, choice: 'same' }
  ])
  t.after(() => editor.destroy())
  const array = editor.root

  seedSimpleDraft(array, 0, 'draft-A')
  seedSimpleDraft(array, 1, 'draft-B')
  const deletedMemo = memoAt(array, 1)

  const deleteEvents = []
  editor.on('deleteRow', value => {
    deleteEvents.push({ value, length: editor.getValue().length, snapshot: JSON.parse(JSON.stringify(editor.getValue())) })
  })

  /* Delete the last row through its per-row delete button. The legacy
     row_cache slot used to revive this exact editor with its hidden draft. */
  click(array.rows[1].delete_button)

  assert.equal(deleteEvents.length, 1)
  assert.deepEqual(deleteEvents[0].value, { enabled: true, choice: 'same' }, 'deleteRow keeps the original deleted value')
  assert.equal(deleteEvents[0].length, 1, 'callback getValue() already observes the final array')
  assert.deepEqual(deleteEvents[0].snapshot, [{ enabled: true, choice: 'same' }])

  assert.equal(array.rows.length, 1)
  assert.equal(array.row_cache.length, 1)
  assert.equal(deletedMemo.jsoneditor, null, 'deleted draft subtree was destroyed and its watchers released')
  assert.equal(deletedMemo.container, null)
  assert.ok(!liveInputValues(editor).some(value => String(value).includes('draft-B')), 'deleted draft DOM is gone')
  assert.equal(memoAt(array, 0).value, 'draft-A', 'surviving row draft is untouched')

  /* Add a new row; the freed slot must build from schema defaults only. */
  click(array.add_row_button)
  assert.equal(array.rows.length, 2)
  const newRow = array.rows[1]
  assert.equal(newRow.path, 'root.1')
  assert.equal(array.row_cache[1], newRow)
  const newChoice = newRow.editors.choice
  assert.equal(newChoice.type, 0)
  assert.equal(newChoice.editors[1], false, 'hidden branch was never built, so no cached draft can resurface')
  assert.deepEqual(newRow.getValue(), { enabled: true, choice: '' })
  assert.ok(!liveInputValues(editor).some(value => String(value).includes('draft-B')))
})

test('external setValue replaces the array and discards dormant drafts, rebuilding branches from data', async t => {
  const { editor } = await mount(simpleSchema(true), [
    { enabled: true, choice: 'same' },
    { enabled: true, choice: 'same' }
  ])
  t.after(() => editor.destroy())
  const array = editor.root

  seedSimpleDraft(array, 0, 'draft-A')
  seedSimpleDraft(array, 1, 'draft-B')
  const oldRow0 = array.rows[0]
  const oldMemo0 = memoAt(array, 0)

  /* Same active JSON: the legacy serialized short-circuit would keep the
     drafts; preserve mode treats setValue as a full business replacement. */
  editor.setValue([
    { enabled: true, choice: 'same' },
    { enabled: true, choice: 'same' }
  ])
  await tick()

  assert.equal(array.rows.length, 2)
  assert.notEqual(array.rows[0], oldRow0, 'row editors are rebuilt, identity is not inferred')
  assert.equal(oldMemo0.jsoneditor, null)
  assert.equal(array.rows[0].editors.choice.editors[1], false)
  assert.equal(array.rows[1].editors.choice.editors[1], false)
  assert.ok(!liveInputValues(editor).some(value => String(value).includes('draft-')))
  assert.deepEqual(editor.getValue(), [
    { enabled: true, choice: 'same' },
    { enabled: true, choice: 'same' }
  ])

  /* Data that selects the Detail branch rebuilds that branch from the
     supplied value (no draft guessing). */
  editor.setValue([{ enabled: true, choice: { memo: 'from-external' } }])
  await tick()
  assert.equal(array.rows.length, 1)
  const choice = array.rows[0].editors.choice
  assert.equal(choice.type, 1)
  assert.equal(choice.editors[1].editors.memo.getValue(), 'from-external')
  assert.deepEqual(editor.getValue(), [{ enabled: true, choice: { memo: 'from-external' } }])
  assert.equal(editor.validate(editor.getValue()).length, 0)
})

test('inactive oneOf branch dependencies stay suspended; relative deps follow the row; reactivation recomputes; watchers release', async t => {
  const { editor } = await mount(dependencySchema(), [
    { enabled: true, choice: 'same' },
    { enabled: true, choice: 'same' }
  ])
  t.after(() => editor.destroy())
  const array = editor.root

  const actor = array.rows[0]
  const choice = actor.editors.choice
  choice.switchEditor(1)
  const detail = choice.editors[1]
  const memo = detail.editors.memo
  detail.editors.flag.setValue(true)
  memo.setValue('secret-0')

  /* Nested descendant array inside the hidden branch. */
  const tags = detail.editors.tags
  click(tags.add_row_button)
  tags.rows[0].editors.label.setValue('nested-tag')

  /* Toggle the branch a few times; watcher subscriptions must not multiply. */
  choice.switchEditor(0)
  choice.switchEditor(1)
  choice.switchEditor(0)

  /* Change a branch-local sibling dependency while the branch is inactive:
     the suspended callback must not rewrite status/display or the draft. */
  detail.editors.flag.setValue(false)
  assert.equal(memo.dependenciesFulfilled, true, 'inactive branch dependency status is not rewritten')
  assert.equal(memo.container.style.display, 'block', 'inactive branch editor display is not rewritten')
  assert.equal(memo.value, 'secret-0')

  /* Move the actor (index 0 -> 1); relative paths and watchers follow. */
  const moveEvents = []
  editor.on('moveRow', row => moveEvents.push(row))
  click(actor.movedown_button)

  assert.equal(moveEvents[0], actor)
  assert.equal(actor.path, 'root.1')
  assert.equal(memo.path, 'root.1.choice.memo')
  assert.equal(detail.editors.flag.path, 'root.1.choice.flag')
  assert.equal(tags.path, 'root.1.choice.tags')
  assert.equal(editor.watchlist['root.0.choice.flag'] || null, null, 'old index dependency path has no listeners')
  assert.equal(editor.watchlist['root.1.choice.flag'].length, 1, 'memo keeps exactly one rebinded watcher')
  assert.equal(editor.watchlist['root.1.enabled'].length, 1, 'choice keeps exactly one relative watcher')

  /* Each active dependency responds exactly once to one field change. */
  let choiceEvaluations = 0
  const originalEvaluate = choice.evaluateDependencies.bind(choice)
  choice.evaluateDependencies = (...args) => { choiceEvaluations += 1; return originalEvaluate(...args) }

  actor.editors.enabled.setValue(false)
  assert.equal(choiceEvaluations, 1, 'one sibling change triggers one dependency evaluation')
  assert.equal(choice.dependenciesFulfilled, false)
  assert.equal(choice.container.style.display, 'none')
  assert.equal(editor.getValue()[1].choice, undefined, 'dependency-excluded value stays out of getValue')

  actor.editors.enabled.setValue(true)
  assert.equal(choice.dependenciesFulfilled, true)

  /* Reactivate: draft is still there, then the branch recomputes against
     the current index's latest dependency state before publishing. */
  choice.switchEditor(1)
  assert.equal(memo.dependenciesFulfilled, false, 'reactivation recomputes against flag=false at current index')
  assert.equal(memo.container.style.display, 'none')
  assert.equal(memo.value, 'secret-0', 'draft text was never overwritten')
  assert.equal(memo.input.value, 'secret-0')
  assert.equal(editor.validate(editor.getValue()).length, 0, 'business JSON still validates against the original schema')

  detail.editors.flag.setValue(true)
  assert.equal(memo.dependenciesFulfilled, true)
  assert.equal(memo.container.style.display, 'block')
  assert.equal(memo.getValue(), 'secret-0')
  assert.equal(editor.getValue()[1].choice.memo, 'secret-0', 'restored draft joins the value only once dependencies pass')

  /* Destroy releases every dependency listener. */
  editor.destroy()
  const leftover = Object.values(editor.watchlist || {}).filter(callbacks => Array.isArray(callbacks) && callbacks.length > 0)
  assert.equal(leftover.length, 0, 'no dependency watchers survive destroy')
})

test('root-prefixed absolute dependency paths stay absolute after row moves', async t => {
  const { editor } = await mount(absoluteDependencySchema(), [
    { enabled: true, note: 'note-zero' },
    { enabled: true, note: 'note-one' }
  ])
  t.after(() => editor.destroy())
  const array = editor.root

  const note0 = array.rows[0].editors.note
  const note1 = array.rows[1].editors.note
  assert.equal(note0.dependenciesFulfilled, true)
  assert.equal(note1.dependenciesFulfilled, true)
  assert.equal(editor.watchlist['root.0.enabled'].length, 2, 'both absolute deps watch the same absolute path')

  /* Slot 0's enabled flips false: both absolute-dependent notes react. */
  array.rows[0].editors.enabled.setValue(false)
  assert.equal(note0.dependenciesFulfilled, false)
  assert.equal(note1.dependenciesFulfilled, false)
  assert.equal(editor.watchlist['root.0.enabled'].length, 2, 'no duplicate listeners after notification')

  /* Move the second row up: the enabled editors migrate with their rows,
     but the absolute dependency key still means path root.0.enabled, now
     occupied by the moved row (enabled=true). */
  click(array.rows[1].moveup_button)

  assert.equal(editor.getEditor('root.0.enabled').getValue(), true, 'slot 0 now holds the moved row with enabled=true')
  assert.equal(editor.getEditor('root.1.enabled').getValue(), false, 'slot 1 holds the original row with enabled=false')
  /* note1 belonged to the original row 1, now at index 0; note0 to the
     original row 0, now at index 1. */
  assert.equal(note1.path, 'root.0.note')
  assert.equal(note0.path, 'root.1.note')
  assert.equal(note0.dependenciesFulfilled, true, 'absolute dep resolves to the current root.0.enabled')
  assert.equal(note1.dependenciesFulfilled, true, 'the other row also follows the absolute slot, not its own row')
  assert.equal(editor.watchlist['root.0.enabled'].length, 2, 'rebind moved subscriptions without duplicates')

  /* Flipping the current absolute target hides both notes again. */
  editor.getEditor('root.0.enabled').setValue(false)
  assert.equal(note0.dependenciesFulfilled, false)
  assert.equal(note1.dependenciesFulfilled, false)
})

test('drag and drop uses the same identity migration rules and moveRow payload', async t => {
  const { editor } = await mount(simpleSchema(true), [
    { enabled: true, choice: 'same' },
    { enabled: true, choice: 'same' }
  ])
  t.after(() => editor.destroy())
  const array = editor.root

  seedSimpleDraft(array, 0, 'drag-A')
  const rowB = array.rows[1]
  seedSimpleDraft(array, 1, 'drag-B')

  const moveEvents = []
  editor.on('moveRow', row => moveEvents.push(row))

  array.rows[0].container.dispatchEvent(new window.DragEvent('dragstart', { bubbles: true }))
  array.rows[1].container.dispatchEvent(new window.Event('drop', { bubbles: true, cancelable: true }))

  /* Drag row 0 onto row 1 uses the same splice semantics as the legacy
     handler: the dragged row ends at the drop target's index (1), and the
     other row shifts to index 0. */
  assert.equal(array.rows[0], rowB, 'the drop target row shifts to index 0')
  assert.equal(memoAt(array, 0).value, 'drag-B', 'dragged row draft follows to its drop position')
  assert.equal(memoAt(array, 1).value, 'drag-A')
  assert.equal(moveEvents.length, 1)
  assert.equal(moveEvents[0], array.rows[1], 'drag moveRow passes the moved row at the final index')
  assert.equal(moveEvents[0].path, 'root.1')
  assert.equal(window.curDrag, null, 'drag state is cleared after drop')
})

test('arrays without preserve_row_drafts keep the historical index/value behavior', async t => {
  const { editor } = await mount(simpleSchema(false), [
    { enabled: true, choice: 'same' },
    { enabled: true, choice: 'same' }
  ])
  t.after(() => editor.destroy())
  const array = editor.root

  assert.equal(array.preserveRowDrafts, false)

  seedSimpleDraft(array, 0, 'legacy-A')
  seedSimpleDraft(array, 1, 'legacy-B')
  const slot0 = array.rows[0]
  const slot1 = array.rows[1]

  click(array.rows[1].moveup_button)

  /* Legacy structure ops swap active values into fixed slot editors; the
     dormant branch drafts stay attached to their index slots. */
  assert.equal(array.rows[0], slot0, 'slot editors are reused')
  assert.equal(array.rows[1], slot1)
  assert.equal(memoAt(array, 0).value, 'legacy-A', 'draft remains at index 0 (old behavior)')
  assert.equal(memoAt(array, 1).value, 'legacy-B', 'draft remains at index 1 (old behavior)')
  assert.deepEqual(editor.getValue(), [
    { enabled: true, choice: 'same' },
    { enabled: true, choice: 'same' }
  ])
})

test('ships an operable HTML example wired to the editor entry and the new option', () => {
  const htmlPath = fileURLToPath(new URL('../examples/row-drafts.html', import.meta.url))
  const html = readFileSync(htmlPath, 'utf8')
  assert.ok(html.includes('../src/core.js'), 'example imports the production entry')
  assert.ok(html.includes('preserve_row_drafts'), 'example exercises the new array option')
  assert.ok(html.includes('keep_oneof_values: false'), 'example uses retained half-filled branches')
  assert.ok(html.includes('moveRow') && html.includes('copyRow') && html.includes('deleteRow'), 'example logs structure events')
})

test.after(async () => {
  await tick(10)
  await window.happyDOM.close()
})
