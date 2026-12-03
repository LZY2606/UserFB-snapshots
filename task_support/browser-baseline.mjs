import * as CFI from '../epubcfi.js'
import {View} from '../view.js'
import {Overlayer} from '../overlayer.js'
import {textWalker} from '../text-walker.js'
export async function run(check) {
    const parse = body => new DOMParser().parseFromString(`<html xmlns="http://www.w3.org/1999/xhtml"><head/><body>${body}</body></html>`, 'application/xhtml+xml')
    const select = doc => {
        const range = doc.createRange()
        range.setStart(doc.querySelector('em').firstChild, 0)
        range.setEnd(doc.querySelector('em').firstChild, 6)
        return range
    }
    await check.group('cfi', async () => {
        const old = parse('<p>Alpha <em>target</em> tail</p>')
        const range = select(old)
        const value = CFI.fromRange(range)
        const restored = CFI.toRange(old, CFI.parse(value))
        check.ok(restored.toString() === 'target', 'CFI restores selected text')
        check.ok(restored.startContainer === range.startContainer && restored.startOffset === 0 && restored.endOffset === 6, 'CFI preserves endpoints')
        const edited = parse('<p>Alpha <em>wrong! target</em> tail</p>')
        const stale = CFI.toRange(edited, CFI.parse(value))
        check.ok(stale.toString() === 'wrong!', 'Structural CFI still resolves to changed text')
        const mixed = parse('<p>甲<em>乙丙</em>丁</p><script>ignored</script><style>ignored</style><p>戊</p>')
        const values = [...textWalker(mixed, function* (strs, makeRange) {
            yield {text: strs.join(''), range: makeRange(0,0,2,1)}
        })]
        check.ok(values[0].text === '甲乙丙丁戊', 'Production walker excludes script/style')
        check.ok(values[0].range.toString() === '甲乙丙丁', 'Production walker builds cross-node Range')
        check.observe('cfi', {normal: restored.toString(), stale: stale.toString(), stream: values[0].text})
    })
    await check.group('reader', async () => {
        const view = new View()
        document.body.append(view)
        const bodies = ['<p>Alpha <em>target</em> tail</p>', '<p>Second chapter</p>']
        const urls = []
        const book = {
            metadata: {language: 'en'}, toc: [],
            sections: bodies.map((_,index) => ({id: 'chapter-'+index, size: 80,
                load() { const url = URL.createObjectURL(new Blob([`<!doctype html><html><head><meta charset="utf-8"></head><body>${bodies[index]}</body></html>`], {type: 'text/html'})); urls.push(url); return url },
                unload() {},
            })),
            splitTOCHref: href => [href, null],
            getTOCFragment: (doc,id) => doc.getElementById(id),
        }
        let loaded = 0, drawn = null, shown = null
        view.addEventListener('load', () => loaded++)
        view.addEventListener('draw-annotation', e => {drawn = e.detail.range; e.detail.draw(Overlayer.highlight)})
        view.addEventListener('show-annotation', e => {shown = e.detail.range})
        await view.open(book)
        await view.goTo(0)
        const {doc,overlayer} = view.renderer.getContents()[0]
        check.ok(doc.querySelector('em').textContent === 'target' && loaded === 1, 'Real paginator loaded chapter')
        const value = view.getCFI(0, select(doc))
        check.ok(view.resolveCFI(value).anchor(doc).toString() === 'target', 'View CFI route works')
        await view.addAnnotation({value})
        check.ok(drawn?.toString() === 'target' && overlayer.element.childElementCount === 1, 'View draws real Overlayer')
        await view.showAnnotation({value})
        check.ok(shown?.toString() === 'target', 'View navigation shows annotation')
        view.style.width = '520px'
        await new Promise(resolve => setTimeout(resolve, 60))
        check.ok(view.resolveCFI(value).anchor(doc).toString() === 'target', 'Layout resize preserves CFI content')
        await view.goTo(1)
        bodies[0] = '<p>Alpha <em>wrong! target</em> tail</p>'
        await view.goTo(0)
        const fresh = view.renderer.getContents()[0].doc
        check.ok(fresh !== doc && loaded === 3, 'Chapter navigation rebuilds Document')
        await view.addAnnotation({value})
        check.ok(drawn?.toString() === 'wrong!', 'Current annotation path trusts stale structural CFI')
        check.ok(typeof view.captureAnnotationGroup === 'undefined' && typeof view.setAnnotationGroup === 'undefined', 'New group APIs absent upstream')
        check.observe('reader', {loads:loaded, oldValue:value, staleDraw:drawn.toString(), groupAPIs:'absent'})
        view.close()
        view.remove()
        for (const url of urls) URL.revokeObjectURL(url)
    })
}
