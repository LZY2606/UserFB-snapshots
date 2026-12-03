import * as DOM from './vendor/slimdom.js'
export async function run(check) {
    globalThis.Node = DOM.Node
    globalThis.NodeFilter = {SHOW_ELEMENT:1,SHOW_TEXT:4,SHOW_CDATA_SECTION:8,FILTER_ACCEPT:1,FILTER_REJECT:2,FILTER_SKIP:3}
    globalThis.HTMLElement = class extends EventTarget {attachShadow() {return {append(){}}}}
    globalThis.customElements = {define(){}}
    const parse = body => {
        const doc = DOM.parseXmlDocument(`<html xmlns="http://www.w3.org/1999/xhtml"><head/><body>${body}</body></html>`)
        doc.body = doc.getElementsByTagName('body')[0]
        return doc
    }
    const original = parse('<p>Alpha <em>target</em> tail</p>')
    globalThis.document = original
    const CFI = await import('../epubcfi.js')
    const {View} = await import('../view.js')
    const range = original.createRange()
    range.setStart(original.getElementsByTagName('em')[0].firstChild,0)
    range.setEnd(original.getElementsByTagName('em')[0].firstChild,6)
    await check.group('cfi', async () => {
        const value = CFI.fromRange(range)
        const restored = CFI.toRange(original,CFI.parse(value))
        check.ok(restored.toString()==='target','CFI restores selected text')
        check.ok(restored.startContainer===range.startContainer && restored.startOffset===0 && restored.endOffset===6,'CFI preserves endpoints')
        const edited = parse('<p>Alpha <em>wrong! target</em> tail</p>')
        const stale = CFI.toRange(edited,CFI.parse(value))
        check.ok(stale.toString()==='wrong!','Structural CFI still resolves after content changes')
        check.observe('cfi',{normal:restored.toString(),stale:stale.toString()})
    })
    await check.group('view', async () => {
        // Only View's CFI methods are exercised here; this is not a renderer or layout simulation.
        const view = new View()
        view.book = {sections:[{id:'chapter'}]}
        const value = view.getCFI(0,range)
        const resolved = view.resolveCFI(value)
        check.ok(resolved.index===0,'View restores chapter index')
        check.ok(resolved.anchor(original).toString()==='target','View CFI routes to original selection')
        const edited = parse('<p>Alpha <em>wrong! target</em> tail</p>')
        check.ok(resolved.anchor(edited).toString()==='wrong!','View route does not validate original quote')
        const again = parse('<p>Alpha <em>target</em> tail</p>')
        check.ok(resolved.anchor(again).toString()==='target','CFI works in fresh equivalent Document')
        check.ok(typeof view.captureAnnotationGroup==='undefined' && typeof view.setAnnotationGroup==='undefined','Group restoration APIs absent upstream')
        check.observe('view',{index:resolved.index,value,staleText:resolved.anchor(edited).toString(),scope:'CFI production methods; no renderer or layout'})
    })
}
