import fs from 'node:fs'
import path from 'node:path'
import { JSDOM } from 'jsdom'

const root = process.cwd()
const file = path.join(root, 'teleport-responsive.html')

const dom = await JSDOM.fromFile(file, {
    pretendToBeVisual: true,
    runScripts: 'dangerously',
    resources: 'usable',
    url: 'file://' + file,
})

const { window } = dom
const tick = (ms = 40) => new Promise(r => setTimeout(r, ms))

try {
    // Wait for Alpine to boot...
    await tick(200)

    let doc = window.document

    if (window.innerWidth < 768) throw Error('expected wide default viewport')

    if (! doc.querySelector('#sidebar-slot .panel')) throw Error('panel should start in the sidebar slot')
    if (doc.querySelector('#footer-slot .panel')) throw Error('panel should not be in the footer yet')

    // Type into the input...
    let input = doc.querySelector('#sidebar-slot input')
    input.value = 'hello panel'
    input.dispatchEvent(new window.Event('input', { bubbles: true }))
    await tick()

    // Save a note (local x-data state)...
    doc.querySelector('#sidebar-slot .panel button').click()
    await tick()

    // Shrink the viewport below the breakpoint and fire resize...
    window.innerWidth = 500
    window.dispatchEvent(new window.Event('resize'))
    await tick(100)

    if (! doc.querySelector('#footer-slot .panel')) throw Error('panel should move to the footer slot on narrow')
    if (doc.querySelector('#sidebar-slot .panel')) throw Error('panel should have left the sidebar slot')
    if (doc.querySelector('#footer-slot input').value !== '') throw Error('draft was saved, input should be cleared')
    if (! doc.querySelector('#footer-slot .panel li')) throw Error('saved note should survive the move')
    if (doc.querySelector('#footer-slot .panel li').textContent !== 'hello panel') throw Error('saved note text mismatch')

    // Type again while in the footer, then go wide again...
    let input2 = doc.querySelector('#footer-slot input')
    input2.value = 'second draft'
    input2.dispatchEvent(new window.Event('input', { bubbles: true }))
    await tick()

    window.innerWidth = 1200
    window.dispatchEvent(new window.Event('resize'))
    await tick(100)

    if (! doc.querySelector('#sidebar-slot .panel')) throw Error('panel should move back to the sidebar slot')
    if (doc.querySelector('#sidebar-slot input').value !== 'second draft') throw Error('draft should survive the move back')
    if (doc.querySelectorAll('.panel').length !== 1) throw Error('there must only ever be one panel instance')

    console.log('EXAMPLE_OK teleport-responsive.html works: panel moves between sidebar and footer with state intact')
} finally {
    window.close()
}
