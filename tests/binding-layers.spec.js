/**
 * Behavioral spec for petite-vue's opt-in `bindingLayers` mode.
 *
 * This file is environment-neutral: it receives `createApp`, `reactive`,
 * `parseBindDirectiveName` and a `document` from the runner. It is executed
 * by:
 *   - tests/binding-layers.browser.js  (real browser, via the test page or
 *     task_support/run-binding-layers-tests.mjs + headless Chrome)
 *   - verify/jsdom-entry.mjs           (fast local jsdom feedback loop)
 *
 * The scenarios cover:
 *   - bracket argument parsing (dots / nested brackets stay in the expr,
 *     only post-`]` modifiers are extracted)
 *   - raw HTML attributes / v-bind objects / explicit bindings coexisting,
 *     ordered by original declaration position
 *   - object <-> explicit mutual override in both attribute orders
 *   - dynamic target key switching title -> aria-label with lower-layer
 *     restoration
 *   - null/undefined transparency vs false / 0 / '' as real values
 *   - object own-key deletion fallback
 *   - class token merging/withdrawal and per-property style cascade
 *   - invalid dynamic argument error reporting with previous association kept
 *   - v-model value / _value marker cooperation and checkbox true/false-value
 *   - independent binding sources inside v-for rows
 *   - default (non-enabled) behavior unchanged
 */

const tick = (ms = 25) => new Promise((resolve) => setTimeout(resolve, ms))

export async function runBindingLayersTests(env) {
  const { createApp, reactive, parseBindDirectiveName } = env
  const doc = env.doc || env.document

  const results = []
  const hosts = []

  const assert = (cond, message) => {
    if (!cond) throw new Error(message || 'assertion failed')
  }
  const eq = (actual, expected, message) => {
    if (actual !== expected) {
      throw new Error(
        `${message || 'strict equality failed'}: ` +
          `${JSON.stringify(actual)} !== ${JSON.stringify(expected)}`
      )
    }
  }
  const attr = (el, name) => el.getAttribute(name)

  const mount = (template, data, options) => {
    const host = doc.createElement('div')
    host.setAttribute('v-scope', '')
    host.innerHTML = template
    doc.body.appendChild(host)
    const app = createApp(data, options)
    app.mount(host)
    const handle = {
      host,
      app,
      $: (sel) => host.querySelector(sel),
      $$: (sel) => Array.from(host.querySelectorAll(sel))
    }
    hosts.push(handle)
    return handle
  }

  const cleanup = async () => {
    while (hosts.length) {
      const h = hosts.pop()
      try {
        h.app.unmount()
      } catch (e) {
        // ignore teardown noise between cases
      }
      h.host.remove()
    }
    await tick(0)
  }

  const spyConsoleError = () => {
    const calls = []
    const original = console.error
    console.error = (...args) => {
      calls.push(args.map((a) => (a instanceof Error ? a.stack || a.message : String(a))).join(' '))
    }
    return {
      calls,
      restore() {
        console.error = original
      }
    }
  }

  const cases = []
  const test = (name, fn) => cases.push({ name, fn })

  // -------------------------------------------------------------------------
  // 1. Parser: the parameter expression is one expression; modifiers only
  //    live after the closing bracket.
  // -------------------------------------------------------------------------
  test('parser: exact requested syntax', () => {
    const p = parseBindDirectiveName(':[targets[index].name].camel')
    assert(p, 'parser returned a result')
    eq(p.dynamicArg, 'targets[index].name', 'dynamic arg expression')
    eq(p.arg, undefined, 'no static arg')
    eq(p.modifiers && p.modifiers.camel, true, 'camel modifier after ]')
  })

  test('parser: dots and nested brackets inside expression are preserved', () => {
    const p = parseBindDirectiveName(':[targets[0].deep.name].camel')
    eq(p.dynamicArg, 'targets[0].deep.name', 'nested expression preserved')
    eq(p.modifiers.camel, true, 'camel extracted')

    const p2 = parseBindDirectiveName(":[rows[i]['a.b'].name].stop")
    eq(p2.dynamicArg, "rows[i]['a.b'].name", 'quoted brackets preserved')
    eq(p2.modifiers.stop, true, 'stop modifier after ]')
  })

  test('parser: static args keep classic modifier semantics', () => {
    const p = parseBindDirectiveName(':aria-label.camel')
    eq(p.arg, 'aria-label', 'static arg')
    eq(p.modifiers.camel, true, 'static camel modifier')

    const p2 = parseBindDirectiveName(':title')
    eq(p2.arg, 'title', 'plain static arg')
    eq(p2.modifiers, undefined, 'no modifiers')
  })

  test('parser: v-bind forms and non-bind names', () => {
    eq(parseBindDirectiveName('v-bind').arg, undefined, 'object form')
    const p = parseBindDirectiveName('v-bind:[targets[index].name].camel')
    eq(p.dynamicArg, 'targets[index].name', 'v-bind dynamic expression')
    eq(p.modifiers.camel, true, 'v-bind camel')
    eq(parseBindDirectiveName('@click'), null, 'event name not a bind')
    eq(parseBindDirectiveName('v-text'), null, 'other directive not a bind')
  })

  // -------------------------------------------------------------------------
  // 2. Mode off: classic behavior is untouched (baseline smoke + updates).
  // -------------------------------------------------------------------------
  test('default mode: baseline production smoke (object/class/style/v-model)', async () => {
    const data = reactive({
      name: 'Ada',
      classes: { active: true },
      styles: { color: 'red' },
      attrs: { title: 'seed', 'data-key': 'a' }
    })
    const { $ } = mount(
      `<input id="field" class="base" :class="classes" :style="styles" ` +
        `v-bind="attrs" v-model="name">`,
      data
    )
    const el = $('#field')
    eq(el.value, 'Ada', 'v-model initial value')
    eq(attr(el, 'title'), 'seed', 'object bound title')
    eq(attr(el, 'data-key'), 'a', 'object bound data-key')
    assert(el.classList.contains('base'), 'static class')
    assert(el.classList.contains('active'), 'bound class')
    eq(el.style.color, 'red', 'bound style color')

    el.value = 'Grace'
    el.dispatchEvent(new (doc.defaultView || globalThis).Event('input', { bubbles: true }))
    await tick()
    eq(data.name, 'Grace', 'v-model writes back')
    eq(el.value, 'Grace', 'input keeps value')
  })

  test('default mode: classic :title binding reacts and overrides raw attr', async () => {
    const data = reactive({ label: 'one' })
    const { $ } = mount(`<span id="s" title="raw" :title="label"></span>`, data)
    const el = $('#s')
    eq(attr(el, 'title'), 'one', 'binding wins at setup')
    data.label = 'two'
    await tick()
    eq(attr(el, 'title'), 'two', 'binding updates')
  })

  // -------------------------------------------------------------------------
  // 3. Mode enablement via createApp second argument + exact requested syntax.
  // -------------------------------------------------------------------------
  test('bindingLayers: enabled via createApp(data, { bindingLayers: true })', () => {
    const data = reactive({ targets: [{ name: 'title', value: 'Hello' }] })
    const { $ } = mount(
      `<span id="dyn" :[targets[0].name].camel="targets[0].value"></span>`,
      data,
      { bindingLayers: true }
    )
    const el = $('#dyn')
    eq(attr(el, 'title'), 'Hello', 'dynamic key evaluated through evaluator')
    assert(!el.hasAttribute(':[targets[0].name].camel'), 'directive attr removed')
    assert(!el.hasAttribute('targets[index].name'), 'no mangled attribute')
  })

  test('bindingLayers: boolean second arg and data-flag enablement', () => {
    const d1 = reactive({ k: 'title', v: 'bool-ok' })
    const h1 = mount(`<span id="a" :[k]="v"></span>`, d1, true)
    eq(attr(h1.$('#a'), 'title'), 'bool-ok', 'createApp(data, true)')
    h1.app.unmount()
    h1.host.remove()
    hosts.pop()

    const d2 = { bindingLayers: true, k: 'title', v: 'flag-ok' }
    const h2 = mount(`<span id="b" :[k]="v"></span>`, d2)
    eq(attr(h2.$('#b'), 'title'), 'flag-ok', 'createApp({ bindingLayers: true, ... })')
  })

  // -------------------------------------------------------------------------
  // 4. Declaration-order precedence + target switch fallback restoration.
  // -------------------------------------------------------------------------
  test('layers: order precedence and title -> aria-label fallback chain', async () => {
    // NOTE: expressions inside a bracket argument live in an HTML attribute
    // name, which the HTML parser lowercases; use lowercase identifiers here
    // (the requested form uses `targets[index].name`, already lowercase).
    const data = reactive({
      explicitTitle: 'from-explicit',
      obj: { title: 'from-object', 'data-obj': 'o' },
      dynkey: 'title',
      dynVal: 'from-dynamic'
    })
    const { $ } = mount(
      `<div id="layered" title="raw-title" :title="explicitTitle" ` +
        `v-bind="obj" :[dynkey]="dynVal"></div>`,
      data,
      { bindingLayers: true }
    )
    const el = $('#layered')
    // order: raw(0) < :title(1) < v-bind(2) < dynamic(3)
    eq(attr(el, 'title'), 'from-dynamic', 'latest source wins title')
    eq(attr(el, 'data-obj'), 'o', 'object-only key applied')

    // Switch dynamic target title -> aria-label: title must restore to the
    // next lower effective source (object), not be deleted or stale.
    data.dynkey = 'aria-label'
    data.dynVal = 'dyn-aria'
    await tick()
    eq(attr(el, 'aria-label'), 'dyn-aria', 'new dynamic key applied')
    eq(attr(el, 'title'), 'from-object', 'title restored to object layer')

    // Object drops its own title key -> fallback to explicit binding.
    delete data.obj.title
    await tick()
    eq(attr(el, 'title'), 'from-explicit', 'object key deletion falls back to explicit')

    // Explicit source becomes null (no contribution) -> raw HTML restores.
    data.explicitTitle = null
    await tick()
    eq(attr(el, 'title'), 'raw-title', 'null layer falls back to raw attribute')

    // Dynamic targets title again and wins once more.
    data.dynkey = 'title'
    data.dynVal = 'back-dynamic'
    await tick()
    eq(attr(el, 'title'), 'back-dynamic', 'dynamic re-wins after switching back')
    eq(attr(el, 'aria-label'), null, 'old dynamic key removed when target leaves it')
  })

  test('layers: object vs explicit override in both declaration orders', async () => {
    // explicit declared AFTER object -> explicit wins; null -> object restores
    const dataA = reactive({ exp: 'explicit', obj: { title: 'object' } })
    const hA = mount(
      `<div id="a" v-bind="obj" :title="exp"></div>`,
      dataA,
      { bindingLayers: true }
    )
    eq(attr(hA.$('#a'), 'title'), 'explicit', 'later explicit overrides object')
    dataA.exp = null
    await tick()
    eq(attr(hA.$('#a'), 'title'), 'object', 'explicit null restores object')

    // explicit declared BEFORE object -> object wins; deleting object key ->
    // explicit restores.
    const dataB = reactive({ exp: 'explicit', obj: { title: 'object' } })
    const hB = mount(
      `<div id="b" :title="exp" v-bind="obj"></div>`,
      dataB,
      { bindingLayers: true }
    )
    eq(attr(hB.$('#b'), 'title'), 'object', 'later object overrides explicit')
    delete dataB.obj.title
    await tick()
    eq(attr(hB.$('#b'), 'title'), 'explicit', 'object key deletion restores explicit')
  })

  test('layers: switching target restores raw lower source (camel syntax)', async () => {
    const data = reactive({ targets: [{ name: 'title', value: 'dyn-title' }] })
    const { $ } = mount(
      `<span id="sw" title="static-title" :[targets[0].name].camel="targets[0].value"></span>`,
      data,
      { bindingLayers: true }
    )
    const el = $('#sw')
    eq(attr(el, 'title'), 'dyn-title', 'dynamic title overrides raw')
    data.targets[0].name = 'aria-label'
    data.targets[0].value = 'dyn-aria'
    await tick()
    eq(attr(el, 'aria-label'), 'dyn-aria', 'camel dynamic aria key applied')
    eq(attr(el, 'title'), 'static-title', 'title restored to raw HTML layer')
  })

  // -------------------------------------------------------------------------
  // 5. Null/undefined transparency; false / 0 / '' are real values.
  // -------------------------------------------------------------------------
  test('values: null/undefined contribute nothing; false/0/empty are valid', async () => {
    const data = reactive({ n: null, u: undefined, f: false, z: 0, e: '', s: 'yes' })
    const { $ } = mount(
      `<div id="v" :data-null="n" :data-undef="u" :data-false="f" ` +
        `:data-zero="z" :data-empty="e" :data-str="s"></div>`,
      data,
      { bindingLayers: true }
    )
    const el = $('#v')
    eq(attr(el, 'data-null'), null, 'null source leaves key absent')
    eq(attr(el, 'data-undef'), null, 'undefined source leaves key absent')
    eq(attr(el, 'data-false'), 'false', 'false is a valid attribute value')
    eq(attr(el, 'data-zero'), '0', '0 is a valid value')
    eq(attr(el, 'data-empty'), '', 'empty string is a valid value')
    eq(attr(el, 'data-str'), 'yes', 'string value')

    const cb = mount(
      `<input id="cb" type="checkbox" :disabled="d" :checked="c">`,
      reactive({ d: false, c: false }),
      { bindingLayers: true }
    ).$('#cb')
    eq(cb.disabled, false, 'false disabled property')
    eq(cb.checked, false, 'false checked property')
  })

  test('values: null on an upper layer falls through to lower value', async () => {
    const data = reactive({ upper: 'upper' })
    const { $ } = mount(
      `<div id="fall" data-x="base" :data-x="upper"></div>`,
      data,
      { bindingLayers: true }
    )
    const el = $('#fall')
    eq(attr(el, 'data-x'), 'upper', 'upper wins')
    data.upper = null
    await tick()
    eq(attr(el, 'data-x'), 'base', 'null upper restores raw lower')
    data.upper = 0
    await tick()
    eq(attr(el, 'data-x'), '0', '0 overrides lower as real value')
    data.upper = false
    await tick()
    eq(attr(el, 'data-x'), 'false', 'false overrides lower as real value')
  })

  // -------------------------------------------------------------------------
  // 6. Invalid dynamic arguments: report + keep previous valid association.
  // -------------------------------------------------------------------------
  test('dynamic arg: invalid non-string / illegal name reports error and keeps old binding', async () => {
    const data = reactive({ dynkey: 'title', dynVal: 'good' })
    const spy = spyConsoleError()
    const invalidCount = () =>
      spy.calls.filter((m) => m.includes('Invalid dynamic v-bind argument')).length
    try {
      const { $ } = mount(
        `<div id="err" title="raw-fallback" :[dynkey]="dynVal"></div>`,
        data,
        { bindingLayers: true }
      )
      const el = $('#err')
      eq(attr(el, 'title'), 'good', 'valid first association applied')
      eq(invalidCount(), 0, 'no error for valid key')

      data.dynkey = 123
      await tick()
      assert(invalidCount() >= 1, 'error reported for number key')
      eq(attr(el, 'title'), 'good', 'previous association retained after non-string key')

      data.dynkey = 'bad name'
      await tick()
      assert(invalidCount() >= 2, 'error reported for illegal name')
      eq(attr(el, 'title'), 'good', 'previous association retained after illegal name')

      // null/undefined is NOT an error: transient no-binding -> lower restore.
      const countBeforeNull = invalidCount()
      data.dynkey = null
      await tick()
      eq(invalidCount(), countBeforeNull, 'null key is not an invalid-arg error')
      eq(attr(el, 'title'), 'raw-fallback', 'null key drops source and restores lower')

      // Recover with a valid key.
      data.dynkey = 'aria-label'
      data.dynVal = 'recovered'
      await tick()
      eq(attr(el, 'aria-label'), 'recovered', 'valid key after error works')
    } finally {
      spy.restore()
    }
  })

  test('dynamic arg: invalid on first run reports and binds nothing', async () => {
    const data = reactive({ badkey: { nope: true }, v: 'x' })
    const spy = spyConsoleError()
    try {
      const { $ } = mount(
        `<div id="first-err" :[badkey]="v"></div>`,
        data,
        { bindingLayers: true }
      )
      await tick()
      assert(spy.calls.some((m) => m.includes('Invalid dynamic v-bind argument')), 'first-run error reported')
      const names = Array.from($('#first-err').attributes).map((a) => a.name)
      assert(!names.some((n) => n.includes('nope')), 'no attribute from invalid object key')
    } finally {
      spy.restore()
    }
  })

  // -------------------------------------------------------------------------
  // 7. class: union of normalized tokens; withdrawal removes only own tokens.
  // -------------------------------------------------------------------------
  test('class: static + binding + object tokens merge and withdraw per source', async () => {
    const data = reactive({
      dynClass: ['dyn-a', { 'dyn-b': true, 'dyn-off': false }],
      objCls: { class: { 'obj-c': true, 'obj-d': false } }
    })
    const { $ } = mount(
      `<div id="cls" class="static-a static-b" :class="dynClass" v-bind="objCls"></div>`,
      data,
      { bindingLayers: true }
    )
    const el = $('#cls')
    for (const token of ['static-a', 'static-b', 'dyn-a', 'dyn-b', 'obj-c']) {
      assert(el.classList.contains(token), `class token ${token} present`)
    }
    assert(!el.classList.contains('dyn-off'), 'false class token omitted')
    assert(!el.classList.contains('obj-d'), 'object false class token omitted')

    data.dynClass = null
    await tick()
    assert(!el.classList.contains('dyn-a'), 'withdrawn explicit class tokens removed')
    assert(!el.classList.contains('dyn-b'), 'withdrawn explicit class tokens removed')
    assert(el.classList.contains('static-a') && el.classList.contains('obj-c'), 'other class layers remain')

    data.objCls = {}
    await tick()
    eq(el.getAttribute('class'), 'static-a static-b', 'only static tokens remain in order')
  })

  test('class: dynamic source leaving class removes only its own contribution', async () => {
    const data = reactive({ clskey: 'class', clsVal: 'dynamic-token' })
    const { $ } = mount(
      `<div id="dyncls" class="base" :[clskey]="clsVal"></div>`,
      data,
      { bindingLayers: true }
    )
    const el = $('#dyncls')
    assert(el.classList.contains('base') && el.classList.contains('dynamic-token'), 'dynamic class merged')

    data.clskey = 'data-x'
    data.clsVal = 'moved'
    await tick()
    assert(el.classList.contains('base'), 'static class survives')
    assert(!el.classList.contains('dynamic-token'), 'own dynamic class token withdrawn')
    eq(attr(el, 'data-x'), 'moved', 'source now binds the new key')
  })

  // -------------------------------------------------------------------------
  // 8. style: per-property cascade and per-source withdrawal restoration.
  // -------------------------------------------------------------------------
  test('style: per-property cascade across raw / explicit / object layers', async () => {
    const data = reactive({
      dynStyle: { color: 'green', fontSize: '12px' },
      // object binding carrying a nested `style` contribution
      objWrap: { style: { color: 'blue', margin: '10px' } }
    })
    const { $ } = mount(
      `<div id="sty" style="color: red; font-weight: bold;" ` +
        `:style="dynStyle" v-bind="objWrap"></div>`,
      data,
      { bindingLayers: true }
    )
    const el = $('#sty')
    eq(el.style.color, 'blue', 'later object style wins color')
    eq(el.style.fontWeight, 'bold', 'raw-only property survives')
    eq(el.style.fontSize, '12px', 'explicit-only property applied')
    eq(el.style.margin, '10px', 'object-only property applied')

    data.dynStyle = null
    await tick()
    eq(el.style.color, 'blue', 'object color still wins after explicit leaves')
    eq(el.style.fontSize, '', 'explicit-only property withdrawn')
    eq(el.style.fontWeight, 'bold', 'raw style intact')

    data.objWrap = {}
    await tick()
    eq(el.style.color, 'red', 'color restores to raw after object leaves')
    eq(el.style.margin, '', 'object-only margin withdrawn')
    eq(el.style.fontWeight, 'bold', 'raw font-weight intact')

    data.dynStyle = { color: 'purple', background: 'yellow' }
    await tick()
    eq(el.style.color, 'purple', 'explicit re-added overrides raw')
    eq(el.style.backgroundColor, 'yellow', 'new explicit property applied')
  })

  test('style: dynamic source leaving style withdraws only its properties', async () => {
    const data = reactive({ stykey: 'style', styVal: { color: 'teal' } })
    const { $ } = mount(
      `<div id="dynsty" style="border: 1px solid black;" :[stykey]="styVal"></div>`,
      data,
      { bindingLayers: true }
    )
    const el = $('#dynsty')
    eq(el.style.color, 'teal', 'dynamic style property applied')
    assert(el.style.border.includes('black'), 'raw border style present')

    data.stykey = 'data-y'
    data.styVal = 'left-style'
    await tick()
    eq(el.style.color, '', 'dynamic color withdrawn')
    assert(el.style.border.includes('black'), 'raw border restored/kept')
    eq(attr(el, 'data-y'), 'left-style', 'source moved to plain key')
  })

  test('style: string cssText and !important priority pass through', () => {
    const data = reactive({ s: 'color: orange;', imp: { color: 'red !important' } })
    const h1 = mount(`<div id="ss" :style="s"></div>`, data, { bindingLayers: true })
    eq(h1.$('#ss').style.color, 'orange', 'string style applied')

    const h2 = mount(`<div id="imp" :style="imp"></div>`, data, { bindingLayers: true })
    const el = h2.$('#imp')
    eq(el.style.color, 'red', 'important value applied')
    eq(el.style.getPropertyPriority('color'), 'important', '!important preserved')
  })

  // -------------------------------------------------------------------------
  // 9. v-model cooperation: value raw marker + checkbox true/false-value.
  // -------------------------------------------------------------------------
  test('v-model: :value layer keeps _value marker and two-way binding', async () => {
    const data = reactive({ name: 'initial', valueLayer: 'layer-value' })
    const { $ } = mount(
      `<input id="vm" v-model="name" :value="valueLayer">`,
      data,
      { bindingLayers: true }
    )
    const el = $('#vm')
    // v-model runs after the :value layer and owns the visible value; the
    // layer applier still recorded the raw marker used by model helpers.
    eq(el._value, 'layer-value', '_value raw marker recorded by layer applier')
    eq(el.value, 'initial', 'v-model initial value wins visible input')

    el.value = 'user-input'
    el.dispatchEvent(new (doc.defaultView || globalThis).Event('input', { bubbles: true }))
    await tick()
    eq(data.name, 'user-input', 'input event writes model')

    data.name = 'programmatic'
    await tick()
    eq(el.value, 'programmatic', 'model update writes input')
  })

  test('v-model: checkbox true-value/false-value markers work through layers', async () => {
    const data = reactive({ checked: 'on' })
    const { $ } = mount(
      `<input id="cb" type="checkbox" v-model="checked" ` +
        `:true-value="'on'" :false-value="'off'">`,
      data,
      { bindingLayers: true }
    )
    const el = $('#cb')
    eq(el._trueValue, 'on', '_trueValue marker set via layer')
    eq(el._falseValue, 'off', '_falseValue marker set via layer')
    eq(el.checked, true, 'model value matches true-value')

    el.checked = false
    el.dispatchEvent(new (doc.defaultView || globalThis).Event('change', { bubbles: true }))
    await tick()
    eq(data.checked, 'off', 'unchecking writes false-value')
  })

  // -------------------------------------------------------------------------
  // 10. v-for rows: each row is an independent binding source.
  // -------------------------------------------------------------------------
  test('v-for: per-row dynamic sources are independent and update separately', async () => {
    const data = reactive({
      rows: [
        { id: 1, name: 'title', value: 'row-one-title' },
        { id: 2, name: 'aria-label', value: 'row-two-aria' }
      ]
    })
    const { $$ } = mount(
      `<div id="rows" v-for="(row, i) in rows" :key="row.id">` +
        `<span class="row-base" title="row-static" :[row.name].camel="row.value" :data-i="i"></span>` +
        `</div>`,
      data,
      { bindingLayers: true }
    )
    const spans = $$('span')
    eq(spans.length, 2, 'two rows rendered')
    eq(attr(spans[0], 'title'), 'row-one-title', 'row 1 dynamic title overrides static')
    eq(attr(spans[1], 'aria-label'), 'row-two-aria', 'row 2 dynamic aria-label')
    eq(attr(spans[1], 'title'), 'row-static', 'raw title layer remains where dynamic targets another key')
    eq(attr(spans[0], 'data-i'), '0', 'row index 0')
    eq(attr(spans[1], 'data-i'), '1', 'row index 1')
    assert(spans[0].classList.contains('row-base'), 'row static class')

    data.rows[0].name = 'aria-label'
    data.rows[0].value = 'row-one-aria'
    await tick()
    eq(attr(spans[0], 'aria-label'), 'row-one-aria', 'row 1 target switched')
    eq(attr(spans[0], 'title'), 'row-static', 'row 1 old key restores to its raw lower source')
    eq(attr(spans[1], 'aria-label'), 'row-two-aria', 'row 2 untouched by row 1 update')

    data.rows[1].value = 'row-two-changed'
    await tick()
    eq(attr(spans[1], 'aria-label'), 'row-two-changed', 'row 2 own update')
    eq(attr(spans[0], 'aria-label'), 'row-one-aria', 'row 1 still independent')
  })

  // -------------------------------------------------------------------------
  // Run all cases sequentially.
  // -------------------------------------------------------------------------
  for (const c of cases) {
    try {
      await c.fn()
      results.push({ name: c.name, ok: true })
    } catch (e) {
      results.push({ name: c.name, ok: false, error: (e && e.stack) || String(e) })
    }
    await cleanup()
  }

  return results
}
