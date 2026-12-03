// End-to-end smoke for examples/binding-layers.html: extract its inline
// module, bundle it with esbuild against src, and drive the real markup in
// jsdom (clicks, target switching, layer controls, snapshot refs).
import fs from 'node:fs'
import path from 'node:path'
import { fileURLToPath, pathToFileURL } from 'node:url'
import { createRequire } from 'node:module'
import { JSDOM } from 'jsdom'

const here = path.dirname(fileURLToPath(import.meta.url))
const root = path.resolve(here, '..')
const require = createRequire(import.meta.url)
const esbuild = await import(
  pathToFileURL(path.join(root, 'task_support/node_modules/esbuild/lib/main.js')).href
)

const htmlPath = path.join(root, 'examples', 'binding-layers.html')
const html = fs.readFileSync(htmlPath, 'utf8')
const inline = html.match(/<script type="module">([\s\S]*?)<\/script>/)[1]

const outfile = path.join(here, '.build', 'example.cjs')
await esbuild.build({
  stdin: {
    contents: inline,
    resolveDir: path.join(root, 'examples'),
    sourcefile: path.join(root, 'examples', 'binding-layers.inline.js'),
    loader: 'js'
  },
  bundle: true,
  format: 'cjs',
  platform: 'node',
  outfile,
  define: {
    'process.env.NODE_ENV': '"development"',
    'import.meta.env.DEV': 'false',
    'import.meta.env.PROD': 'true'
  },
  nodePaths: [path.join(root, 'task_support/node_modules')],
  logLevel: 'warning'
})

const dom = new JSDOM(html, {
  url: 'http://localhost/examples/binding-layers.html',
  pretendToBeVisual: true
})
const { window } = dom
globalThis.window = window
globalThis.document = window.document
for (const key of ['Node','Element','HTMLElement','HTMLInputElement','HTMLSelectElement','HTMLOptionElement','HTMLTemplateElement','SVGElement','Text','Event','MouseEvent','DocumentFragment']) {
  if (window[key] !== undefined) globalThis[key] = window[key]
}

require(outfile)

const tick = (ms = 30) => new Promise((r) => setTimeout(r, ms))
let failures = 0
const check = (cond, msg) => {
  console.log((cond ? 'PASS  ' : 'FAIL  ') + msg)
  if (!cond) failures++
}
const doc = window.document
const byText = (rootEl, tag, text) =>
  [...rootEl.querySelectorAll(tag)].find((el) => el.textContent.trim() === text)
const clickText = (rootEl, tag, text) => {
  const btn = byText(rootEl, tag, text)
  if (!btn) throw new Error('button not found: ' + text)
  btn.click()
}

await tick(50)

const cards = doc.querySelectorAll('.control-card')
check(cards.length === 3, `renders 3 control cards (got ${cards.length})`)

const inputs = [...doc.querySelectorAll('.control-card input.cfg-input')]
check(inputs.length === 3, '3 card inputs')

// Card 1: target title -> dynamic wins over static title fallback
check(inputs[0].getAttribute('title') === '客户名称提示（动态）', 'card1 dynamic title applied')
// Card 2: target aria-label with .camel -> reflected attribute
check(inputs[1].getAttribute('aria-label') === '邮箱输入框的无障碍名称', 'card2 camel aria-label applied')
// Card 3: target placeholder -> dynamic placeholder wins over explicit fallback
check(inputs[2].placeholder === '动态 placeholder 文本', 'card3 dynamic placeholder wins')
check(inputs[2].disabled === true && inputs[2].hasAttribute('disabled'), 'card3 boolean disabled=true')

const select = doc.querySelector('.toolbar select')
check(select && select.options.length === 3, 'target-row select has 3 options')
check(select.value === '0', 'select v-model activeIndex=0 (raw _value marker)')

// Toggle card 1 target to aria-label -> old title restores to static raw
clickText(cards[0], 'button', 'aria-label')
await tick()
check(inputs[0].getAttribute('aria-label') === '客户名称提示（动态）', 'card1 switched to aria-label keeps value')
check(inputs[0].getAttribute('title') === '静态 title 兜底来源', 'card1 title restored to static raw layer')

// Switch back to title -> dynamic re-wins, aria-label withdrawn
clickText(cards[0], 'button', 'title')
await tick()
check(inputs[0].getAttribute('title') === '客户名称提示（动态）', 'card1 switched back to title')
check(inputs[0].getAttribute('aria-label') === null, 'card1 old aria-label withdrawn')

// Boolean false toggle on card 3
const toggleDisabledBtn = [...cards[2].querySelectorAll('button')].find((b) =>
  b.textContent.includes('disabled:'))
toggleDisabledBtn.click()
await tick()
check(inputs[2].disabled === false && !inputs[2].hasAttribute('disabled'), 'card3 disabled toggled to false (valid boolean)')

// Section 2 layering lab (scope to the second <section class="panel"> because
// the same target-key button labels also exist in Section 1)
const panels = doc.querySelectorAll('section.panel')
const panel2 = panels[1]
const stage = panel2.querySelector('.layer-stage button')
check(stage !== null, 'section2 layer demo button exists')
check(stage.getAttribute('title') === 'dynamic-layer-value', 'section2 initial top dynamic title wins')

// Move dynamic target to aria-label -> title falls to object layer
clickText(panel2, 'button', 'aria-label')
await tick()
check(stage.getAttribute('aria-label') === 'dynamic-layer-value', 'section2 dynamic aria applied')
check(stage.getAttribute('title') === 'object-title', 'section2 title restored to object layer')

// Delete object title key -> explicit binding restores
clickText(doc, 'button', '删除对象 own key: title')
await tick()
check(stage.getAttribute('title') === 'explicit-title-from-binding', 'object key deletion restores explicit title')

// Explicit title null -> raw HTML restores
clickText(doc, 'button', '显式 title 置 null')
await tick()
check(stage.getAttribute('title') === 'raw-title：原始 HTML 层', 'explicit null restores raw HTML title')

// Snapshot via ref + method
clickText(doc, 'button', '刷新 DOM 快照')
await tick()
const snap = doc.getElementById('app').querySelectorAll('pre.snapshot')[0].textContent
check(snap.includes('raw-title：原始 HTML 层'), 'ref-based DOM snapshot shows restored raw title')

// Section 3 class/style
const cs = doc.getElementById('cs-demo')
clickText(doc, 'button', ':style 设绿色 18px')
await tick()
check(cs.style.color === 'rgb(5, 150, 105)' || cs.style.color === '#059669', 'section3 explicit style color applied (' + cs.style.color + ')')
clickText(doc, 'button', '对象层 style：蓝色 + margin')
await tick()
check(cs.style.color === 'rgb(37, 99, 235)' || cs.style.color === '#2563eb', 'section3 object style overrides color per-property')
check(cs.style.margin === '12px', 'section3 object margin applied')
clickText(doc, 'button', '撤去 :style')
await tick()
check(cs.style.color === 'rgb(37, 99, 235)' || cs.style.color === '#2563eb', 'section3 explicit style withdrawn, object color remains')
clickText(doc, 'button', '刷新样式快照')
await tick()
const csSnap = doc.getElementById('app').querySelectorAll('pre.snapshot')[1].textContent
check(csSnap.includes('cs-box') && csSnap.includes('static-a'), 'class tokens present in style snapshot')

// Class token add/withdraw
clickText(doc, 'button', '添加 :class 动态 token')
await tick()
check(cs.classList.contains('dyn-a') && cs.classList.contains('dyn-b'), 'dynamic class tokens added')
clickText(doc, 'button', '撤去 :class 来源')
await tick()
check(!cs.classList.contains('dyn-a') && !cs.classList.contains('dyn-b'), 'dynamic class tokens withdrawn')
check(cs.classList.contains('static-a') && cs.classList.contains('static-b'), 'static class tokens remain')

console.log(`\nEXAMPLE_SMOKE_${failures === 0 ? 'PASS' : 'FAIL'} (${failures} failures)`)
process.exit(failures === 0 ? 0 : 1)
