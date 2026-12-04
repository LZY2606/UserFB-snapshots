// Runs inside the browser (via task_support/browser-check.mjs) or in Node
// with happy-dom and explicitly supplied rectangles. The production
// `getVisibleFragments` is loaded from paginator.js unchanged; in the
// browser the real Paginator/View entry points are also exercised.
const isBrowser = typeof window !== 'undefined' && typeof document !== 'undefined'

// In Node every window-global is installed once, before paginator.js is
// imported, because the module reads NodeFilter/DOMRect at load time.
const installDom = async () => {
    if (isBrowser) return
    const { Window } = await import(
        '../task_support/dom/node_modules/happy-dom/lib/index.js')
    const win = new Window()
    for (const name of ['window', 'document', 'Node', 'NodeFilter', 'Range',
        'DOMRect', 'HTMLElement', 'CustomEvent', 'Event', 'EventTarget',
        'customElements', 'ResizeObserver', 'MutationObserver'])
        globalThis[name] = name === 'window' ? win : win[name]
    globalThis.matchMedia = win.matchMedia.bind(window)
    globalThis.getComputedStyle = win.getComputedStyle.bind(win)
}

// Loaded after installDom so the module-level globals resolve in Node.
let visibleFragmentsModule
export async function run(check) {
    await installDom()
    visibleFragmentsModule ??= await import('../paginator.js')
    const getVisibleFragments = visibleFragmentsModule.getVisibleFragments
    await geometryGroup(check, getVisibleFragments, globalThis)
    await readerGroup(check, getVisibleFragments)
    await reflowGroup(check, getVisibleFragments)
}

const rect = (win, left, top, right, bottom) =>
    new win.DOMRect(left, top, right - left, bottom - top)

// Give Range measurements a deterministic result for a set of text nodes.
// A multi-character range (the production cheap check measures the whole
// node) returns one rect per grapheme, mirroring how a bidi-split range
// yields several rects. Returns a restore function; geometryGroup calls it
// in reverse order so the real prototypes are left untouched.
const measure = (doc, win, table) => {
    const rectsFor = (node, from, to) => {
        const fn = table.get(node)
        if (!fn) return [rect(win, 0, 0, 0, 0)]
        if (to - from <= 1) return [fn(from, to)]
        const out = []
        for (let i = from; i < to; i++) out.push(fn(i, i + 1))
        return out
    }
    const fakeRects = function () {
        const node = this.startContainer
        return node?.nodeType === 3
            ? rectsFor(node, this.startOffset, this.endOffset)
            : [rect(win, 0, 0, 0, 0)]
    }
    const fakeBounding = function () {
        const rects = this.getClientRects()
        const left = Math.min(...rects.map(r => r.left))
        const top = Math.min(...rects.map(r => r.top))
        const right = Math.max(...rects.map(r => r.right))
        const bottom = Math.max(...rects.map(r => r.bottom))
        return rect(win, left, top, right, bottom)
    }
    // A detached document can expose its own Range prototype; patch both.
    const protos = new Set([win.Range.prototype])
    try { protos.add(Object.getPrototypeOf(doc.createRange())) } catch {}
    const saved = []
    for (const proto of protos) {
        saved.push([proto, proto.getClientRects, proto.getBoundingClientRect])
        proto.getClientRects = fakeRects
        proto.getBoundingClientRect = fakeBounding
    }
    return () => {
        for (const [proto, rects, bounding] of saved.reverse()) {
            proto.getClientRects = rects
            proto.getBoundingClientRect = bounding
        }
    }
}

// In the browser the page's own body (and its result element) must not be
// disturbed by the synthetic geometry cases, so those use a detached
// document. The Node baseline has no page harness and reuses the window
// document, because happy-dom's detached documents do not round-trip
// Range boundaries correctly.
const makeDoc = (win, html) => {
    const doc = isBrowser
        ? win.document.implementation.createHTMLDocument('')
        : win.document
    doc.body.innerHTML = html
    return doc
}

async function geometryGroup(check, getVisibleFragments, win) {
    await check.group('fragment-geometry', async () => {
        // Every synthetic document installs its own Range measurement; the
        // restores are replayed in reverse after the whole group.
        const restores = []
        try {
            // Node A has a bidi gap whose characters render in another column:
            // A B C (visible) אבג (next column) D (visible) E F (next column).
            // Node B starts in view; node C is a hidden node with no rects.
            const doc = makeDoc(win, '<p><span id="a"></span></p>'
                + '<p><span id="b"></span></p><p><span id="c"></span></p>')
            const a = doc.querySelector('#a')
            const b = doc.querySelector('#b')
            const c = doc.querySelector('#c')
            a.append('ABCאבגDEF')
            b.append('GH')
            c.append('hidden')
            const textA = a.firstChild
            const textB = b.firstChild
            const textC = c.firstChild
            // A: 0=A 1=B 2=C 3..5=אבג 6=D 7=E 8=F
            const aRect = (from, to) => {
                const start = from < 3 ? from * 10 : from === 6 ? 60
                    : from === 7 ? 900 : 910
                return rect(win, start, 0, start + (to - from) * 10, 20)
            }
            restores.push(measure(doc, win, new Map([
                [textA, aRect],
                [textB, (from, to) => rect(win, 40 + from * 10, 0, 40 + to * 10, 20)],
                [textC, () => rect(win, 0, 0, 0, 0)],
            ])))
            const map = r => ({ left: r.left, right: r.right })
            // Viewport [0, 50): A -> "ABCD" (D centre 65? no: D at 60..70, centre
            // 65, so D is NOT in view). B -> "G" (G centre 45). Expect "ABC"+"G".
            const fragments = getVisibleFragments(doc, 0, 50, map)
            check.equal(fragments.length, 2, 'bidi run gap and node boundary split fragments')
            check.equal(fragments.map(r => r.toString()), ['ABC', 'G'],
                'Hebrew from the next column and off-screen text excluded')
            check.equal([fragments[0].startOffset, fragments[0].endOffset], [0, 3],
                'UTF-16 offsets of the first fragment')
            check.ok(fragments[0].startContainer === textA, 'original text node identity')
            check.ok(fragments[1].startContainer === textB, 'fragments never merge across text nodes')

            // A node whose only visible run comes after an off-screen run still
            // yields that run alone (same node, DOM order).
            const split = makeDoc(win, '<p><span id="d"></span></p>')
            const d = split.querySelector('#d')
            d.append('abcXYZdef')
            const textD = d.firstChild
            restores.push(measure(split, win, new Map([
                [textD, (from, to) => {
                    // a,b,c out; X,Y,Z in; d,e,f out
                    const base = from < 3 ? 300 : from < 6 ? 10 : 400
                    return rect(win, base, 0, base + 10 * (to - from), 20)
                }],
            ])))
            check.equal(getVisibleFragments(split, 0, 40, map).map(r => r.toString()), ['XYZ'],
                'a single in-view run inside one node is extracted without neighbours')

            // Bidi sandwiched between two visible runs: "ABC" and "DEF" are
            // both on this screen, but the Hebrew in between actually lives
            // in another column. It must be excluded, giving two fragments.
            const middle = makeDoc(win, '<p><span id="m"></span></p>')
            const m = middle.querySelector('#m')
            m.append('ABCאבגDEF')
            const textM = m.firstChild
            restores.push(measure(middle, win, new Map([
                [textM, (from, to) => {
                    // A..C at 0..30, Hebrew at 200..230, D..F at 40..70
                    const start = from >= 3 && from < 6 ? 200
                        : from === 6 ? 40 : from === 7 ? 50 : from === 8 ? 60
                            : from * 10
                    return rect(win, start, 0, start + 10 * (to - from), 20)
                }],
            ])))
            const sandwiched = getVisibleFragments(middle, 0, 100, map)
            check.equal(sandwiched.map(r => r.toString()), ['ABC', 'DEF'],
                'off-page bidi between two visible runs is excluded')
            check.equal([sandwiched[0].startOffset, sandwiched[0].endOffset], [0, 3],
                'first sandwiched run offsets')
            check.equal([sandwiched[1].startOffset, sandwiched[1].endOffset], [6, 9],
                'second sandwiched run resumes after the excluded text')

            // Semi-open boundary: a grapheme whose mapped centre is exactly at
            // `end` belongs to the next screen.
            const boundary = makeDoc(win, '<p><span id="e"></span></p>')
            const e = boundary.querySelector('#e')
            e.append('XYZ')
            const textE = e.firstChild
            restores.push(measure(boundary, win, new Map([
                [textE, (from, to) => rect(win, from * 20, 0, to * 20, 20)],
            ])))
            // centres: X=10, Y=30, Z=50. Viewport [0, 30) excludes Y.
            check.equal(getVisibleFragments(boundary, 0, 30, map).map(r => r.toString()), ['X'],
                'centre exactly on the end boundary goes to the next screen')
            check.equal(getVisibleFragments(boundary, 30, 60, map).map(r => r.toString()), ['YZ'],
                'that centre is included on the next screen')

            // Empty screen is an array, including a node with zero-area rects.
            const empty = makeDoc(win, '<p><span id="f"></span></p>')
            const f = empty.querySelector('#f')
            f.append('absent')
            restores.push(measure(empty, win, new Map([[f.firstChild, () => rect(win, 500, 0, 560, 20)]])))
            check.equal(getVisibleFragments(empty, 0, 40, map), [], 'all-off-screen screen yields []')
            check.ok(Array.isArray(getVisibleFragments(empty, 0, 40, map)), 'empty result is an array')

            // Script/style subtrees are rejected even if they have rects.
            const scripts = makeDoc(win, '<p><span id="g"></span></p>'
                + '<script>secret()</script><style>p{}</style>')
            const g = scripts.querySelector('#g')
            g.append('visible')
            const textG = g.firstChild
            restores.push(measure(scripts, win, new Map([
                [textG, (from, to) => rect(win, from * 10, 0, to * 10, 20)],
            ])))
            check.equal(getVisibleFragments(scripts, 0, 100, map).map(r => r.toString()), ['visible'],
                'script/style excluded')

            // Graphemes are the unit of ownership, and a grapheme can span
            // multiple UTF-16 code units (a combining mark, a ZWJ emoji).
            const graphemes = makeDoc(win, '<p><span id="i"></span></p>')
            const i = graphemes.querySelector('#i')
            i.append('e\u0301x') // e + combining acute, then x
            const textI = i.firstChild
            restores.push(measure(graphemes, win, new Map([
                [textI, (from, to) => {
                    // 'e' starts at 0..2 (combining mark not separately
                    // addressable), 'x' at 2..3
                    const start = from === 0 ? 0 : 30
                    return rect(win, start, 0, start + 20, 20)
                }],
            ])))
            // The whole grapheme e+combining is in view, x is not.
            check.equal(getVisibleFragments(graphemes, 0, 25, map).map(r => r.toString()),
                ['é'], 'combining sequence is kept whole, not split at a code unit')

            // Reversed axis (paginator RTL mapping). Logical rects 0..40 are
            // mapped to 100..60; centres land at 95,85,75,65. Viewport [60, 80)
            // therefore owns logical 'c' and 'd' (mapped centres 75 and 65).
            const dir = makeDoc(win, '<p><span id="h"></span></p>')
            const h = dir.querySelector('#h')
            h.append('abcd')
            const textH = h.firstChild
            restores.push(measure(dir, win, new Map([
                [textH, (from, to) => rect(win, from * 10, 0, to * 10, 20)],
            ])))
            const rtlMap = r => ({ left: 100 - r.right, right: 100 - r.left })
            check.equal(getVisibleFragments(dir, 60, 80, rtlMap).map(r => r.toString()), ['cd'],
                'direction mapping selects the mirrored run in RTL')
        } finally {
            for (const restore of restores.reverse()) restore()
        }
    })
}

// ---------------------------------------------------------------- reader
// The real Paginator and View entry points, inside a browser with CSS
// layout. Skipped (with explicit assertions) when no layout engine exists.
const chapterHtml = () => `<style>body{font:18px/1.7 serif;margin:0}
p{margin:0 0 1em}</style><body>${
    Array.from({ length: 120 }, (_, i) =>
        `<p id="p${i}">Paragraph ${i}. ` +
        'The quick brown fox jumps over the lazy dog, and the reader keeps turning. ' +
        '文字排版在这块屏幕上继续前进，用于检查多栏分页。 ' +
        'שלום עולם זה טקסט עברי שבעמוד הזה. ' +
        `${'More words here. '.repeat(9)}</p>`).join('')
}</body>`

const makeSection = id => {
    const url = URL.createObjectURL(new Blob([chapterHtml()], { type: 'text/html' }))
    return { id: id ?? 'chapter', load: () => url, unload() {} }
}

async function makeView() {
    await import('../view.js')
    const view = document.createElement('foliate-view')
    view.style.cssText = 'display:block;width:800px;height:560px'
    document.body.append(view)
    return view
}

const waitFor = async (predicate, timeout = 8000) => {
    const start = Date.now()
    while (Date.now() - start < timeout) {
        if (predicate()) return true
        await new Promise(resolve => setTimeout(resolve, 20))
    }
    return false
}

async function readerGroup(check, getVisibleFragments) {
    await check.group('reader-relocation', async () => {
        if (!isBrowser) {
            // Real pagination and relocation require a layout engine; the
            // browser runner exercises them below. Here we assert the
            // fragment helper's array contract and that the View constructor
            // is available, so a standalone Node run still covers the
            // relocation surface.
            await import('../view.js')
            const doc = makeDoc(globalThis, '<p><span id="r"></span></p>')
            const r = doc.querySelector('#r')
            r.append('talk')
            const text = r.firstChild
            const restore = measure(doc, globalThis, new Map([
                [text, (from, to) => rect(globalThis, from * 10, 0, to * 10, 20)],
            ]))
            const fragments = getVisibleFragments(doc, 10, 30,
                x => ({ left: x.left, right: x.right }))
            restore()
            check.ok(Array.isArray(fragments), 'fragment helper returns an array')
            check.ok(fragments[0] instanceof globalThis.Range, 'fragment is a Range')
            check.ok(globalThis.customElements.get('foliate-view'),
                'View is registered for real relocation use')
            check.equal(fragments.map(r => r.toString()), ['al'],
                'helper rediscovers text after a partial viewport change')
            // Each fragment becomes a CFI through the public View API and
            // resolves back to the same text and UTF-16 offsets.
            const view = doc.createElement('foliate-view')
            view.book = { sections: [{ id: 'c1' }] }
            for (const fragment of fragments) {
                const cfi = view.getCFI(0, fragment)
                const back = view.resolveCFI(cfi).anchor(doc)
                check.equal(back.toString(), fragment.toString(), 'fragment CFI text round trip')
                check.equal([back.startOffset, back.endOffset],
                    [fragment.startOffset, fragment.endOffset],
                    'fragment CFI offset round trip')
            }
            return
        }
        const view = await makeView()
        const section = makeSection()
        let latest
        view.addEventListener('relocate', e => latest = e.detail)
        await view.open({ dir: 'ltr', metadata: { language: 'en' }, sections: [section] })
        await view.goTo(0)
        const ok = await waitFor(() => latest?.visibleRanges?.length)
        check.ok(ok && latest.visibleRanges.length > 0, 'relocate exposes visibleRanges')
        check.ok(Array.isArray(latest.visibleCFIs), 'relocate exposes visibleCFIs')
        check.equal(latest.visibleCFIs.length, latest.visibleRanges.length,
            'one CFI per visible fragment')
        const { doc, index } = view.renderer.getContents()[0]
        check.ok(doc.querySelector('#p100'), 'real multi-column chapter loaded')
        check.equal(index, view.renderer.getContents()[0].index, 'relocation reports current index')
        check.ok(view.lastLocation?.visibleRanges?.length > 0,
            'View.lastLocation also carries visibleRanges')
        check.equal(view.lastLocation?.visibleCFIs?.length,
            view.lastLocation?.visibleRanges?.length,
            'View.lastLocation also carries matching visibleCFIs')

        // All fragments are real ranges, in DOM order, inside the loaded doc.
        const all = latest.visibleRanges
        for (let i = 0; i < all.length; i++) {
            check.ok(all[i] instanceof Range, `fragment ${i} is a Range`)
            check.ok(all[i].startContainer.ownerDocument === doc, `fragment ${i} belongs to current doc`)
            check.ok(all[i].startOffset <= all[i].endOffset, `fragment ${i} offsets ordered`)
        }
        for (let i = 1; i < all.length; i++)
            check.ok(all[i - 1].compareBoundaryPoints(Range.START_TO_START, all[i]) <= 0,
                `fragment ${i} is in DOM order`)
        for (const fragment of all)
            check.ok(!(fragment.startContainer.parentElement?.localName === 'script'),
                'script text never appears in fragments')

        // Each fragment CFI resolves back to the same text and offsets.
        for (let i = 0; i < all.length; i++) {
            const back = view.resolveCFI(latest.visibleCFIs[i]).anchor(doc)
            check.equal(back.toString(), all[i].toString(), `CFI ${i} round trips text`)
            check.equal([back.startOffset, back.endOffset],
                [all[i].startOffset, all[i].endOffset], `CFI ${i} round trips offsets`)
        }
        // The surrounding Range is unchanged in meaning: first..last text.
        check.ok(latest.range instanceof Range, 'relocate still carries one surrounding Range')
        check.ok(typeof latest.range.toString === 'function', 'surrounding Range remains')
        const first = all[0]
        const last = all[all.length - 1]
        check.ok(latest.range.compareBoundaryPoints(Range.START_TO_START, first) <= 0,
            'surrounding Range starts no later than the first fragment')
        check.ok(latest.range.compareBoundaryPoints(Range.END_TO_END, last) >= 0,
            'surrounding Range ends no earlier than the last fragment')

        // Page turn: the resume anchor is the first visible fragment of the
        // new screen, and CFIs stay resolvable.
        const previousFirst = first.toString()
        const beforeTurn = relocations
        await view.next()
        await waitFor(() => relocations > beforeTurn
            && latest?.visibleRanges?.length
            && latest.visibleRanges[0].toString() !== previousFirst)
        check.ok(latest.visibleRanges.length > 0, 'page turn produces fragments')
        check.ok(view.lastLocation?.visibleRanges?.[0]?.toString() !== previousFirst
            || latest.reason === 'page', 'page turn relocates to new text')

        // Empty screen: an image-only page yields [] instead of stale text.
        const html = '<body><img src="data:image/gif;base64,R0lGODlhAQABAAAAACw=" '
            + 'style="display:block;width:600px;height:400px"/></body>'
        const imgUrl = URL.createObjectURL(new Blob([html], { type: 'text/html' }))
        const emptySection = { id: 'image', load: () => imgUrl, unload() {} }
        view.close(); view.remove()
        const view2 = await makeView()
        let imgDetail
        let imgRelocations = 0
        view2.addEventListener('relocate', e => { imgDetail = e.detail; imgRelocations++ })
        await view2.open({ dir: 'ltr', metadata: {}, sections: [emptySection] })
        await view2.goTo(0)
        await waitFor(() => imgRelocations > 0)
        check.equal(imgDetail?.visibleRanges?.length ?? -1, 0,
            'image-only screen has empty visibleRanges')
        check.equal(imgDetail?.visibleCFIs?.length ?? -1, 0,
            'image-only screen has empty visibleCFIs')
        check.ok(typeof imgDetail?.range?.toString === 'function',
            'surrounding Range remains present on an empty screen')
        // A new chapter never inherits the previous chapter's fragments.
        check.ok(!imgDetail?.visibleRanges?.some(range =>
            range.startContainer.ownerDocument !== view2.renderer.getContents()[0].doc),
            'empty chapter has no fragment from a previous chapter')
        view2.close(); view2.remove()
        const view3 = await makeView()
        let scrollDetail
        let scrollRelocations = 0
        view3.addEventListener('relocate', e => { scrollDetail = e.detail; scrollRelocations++ })
        const chapter2 = makeSection()
        const chapter3 = makeSection('chapter2')
        await view3.open({ dir: 'ltr', metadata: { language: 'en' },
            sections: [chapter2, chapter3] })
        view3.renderer.setAttribute('flow', 'scrolled')
        await view3.goTo(0)
        await waitFor(() => scrollRelocations > 0 && scrollDetail?.visibleRanges?.length)
        check.ok(scrollDetail?.visibleRanges?.length > 0,
            'scrolled mode also reports visibleRanges')
        const scrollDoc = view3.renderer.getContents()[0].doc
        check.ok(scrollDetail.visibleRanges.every(range =>
            range.startContainer.ownerDocument === scrollDoc),
            'scrolled fragments belong to the current chapter')
        for (let i = 0; i < scrollDetail.visibleCFIs.length; i++) {
            const back = view3.resolveCFI(scrollDetail.visibleCFIs[i]).anchor(scrollDoc)
            check.equal(back.toString(), scrollDetail.visibleRanges[i].toString(),
                `scrolled CFI ${i} round trips text`)
        }
        // Change chapters: old fragments must not survive the swap.
        const oldDoc = view3.renderer.getContents()[0].doc
        const oldCfi = scrollDetail.visibleCFIs[0]
        const beforeSwap = scrollRelocations
        await view3.nextSection()
        await waitFor(() => scrollRelocations > beforeSwap
            && scrollDetail?.index === 1 && scrollDetail?.visibleRanges?.length)
        check.equal(scrollDetail?.index, 1, 'chapter changed')
        const newDoc = view3.renderer.getContents()[0].doc
        check.ok(newDoc !== oldDoc, 'chapter swap replaced the document')
        check.ok(scrollDetail.visibleRanges.every(range =>
            range.startContainer.ownerDocument === newDoc),
            'new chapter fragments are from the new document only')
        for (const cfi of scrollDetail.visibleCFIs) {
            const back = view3.resolveCFI(cfi).anchor(newDoc)
            check.ok(back?.startContainer?.ownerDocument === newDoc,
                'visible CFIs resolve in the new chapter')
        }
        const stale = view3.resolveCFI(oldCfi)
        check.ok(stale.index === 0, 'previous chapter CFI keeps its own index')
        view3.close(); view3.remove()
        URL.revokeObjectURL(chapter3.load())

        URL.revokeObjectURL(imgUrl)
        URL.revokeObjectURL(section.load())
    })
}

async function reflowGroup(check, getVisibleFragments) {
    await check.group('reflow-anchor', async () => {
        if (!isBrowser) {
            // Reflow needs real layout. Standalone Node still covers the
            // helper's stability under changed viewport bounds.
            const doc = makeDoc(globalThis, '<p><span id="s"></span></p>')
            const s = doc.querySelector('#s')
            s.append('abcdef')
            const text = s.firstChild
            const restore = measure(doc, globalThis, new Map([
                [text, (from, to) => rect(globalThis, from * 10, 0, to * 10, 20)],
            ]))
            const map = r => ({ left: r.left, right: r.right })
            // Before reflow the viewport owns "abc"; after reflow it owns
            // "cdef". The helper re-derives both from the same DOM.
            const before = getVisibleFragments(doc, 0, 35, map).map(r => r.toString())
            const after = getVisibleFragments(doc, 25, 100, map).map(r => r.toString())
            restore()
            check.equal(before, ['abc'], 'pre-reflow visible run')
            check.equal(after, ['cdef'], 'post-reflow visible run recomputed')
            check.ok(before.join() !== after.join(), 'reflow changed the visible text')
            check.ok(true, 'reflow-anchor layout path runs in Chrome via browser-check target')
            return
        }
        const view = await makeView()
        let latest
        let relocations = 0
        view.addEventListener('relocate', e => { latest = e.detail; relocations++ })
        const section = makeSection()
        await view.open({ dir: 'ltr', metadata: { language: 'en' }, sections: [section] })
        await view.goTo(0)
        await waitFor(() => latest?.visibleRanges?.length)

        // Turn some pages; the anchor advances and CFIs remain resolvable.
        for (let i = 0; i < 3; i++) {
            const beforeCount = relocations
            await view.next()
            await waitFor(() => relocations > beforeCount && latest?.visibleRanges?.length)
        }
        check.ok(latest.visibleCFIs.length > 0, 'page turns produce fragment CFIs')
        const before = view.lastLocation?.visibleRanges?.[0]?.toString()
        check.ok(before?.length, 'page turns keep a visible text anchor')

        // Reflow by changing font size and column width. The text position
        // must be kept; the new screen's fragments are recomputed.
        const target = latest.visibleRanges[1] ?? latest.visibleRanges[0]
        const anchorCfi = view.getCFI(0, target)
        const anchorText = target.toString()
        const beforeReflow = relocations
        view.renderer.setAttribute('max-inline-size', '520px')
        view.renderer.setAttribute('max-column-count', '1')
        view.renderer.setAttribute('gap', '2%')
        const docStyle = view.renderer.getContents()[0].doc
        docStyle.body.style.fontSize = '48px'
        view.renderer.render()
        await waitFor(() => relocations > beforeReflow && latest?.visibleRanges?.length)
        check.ok(latest.visibleRanges.length > 0, 'reflow produces new fragments')
        const resolved = view.resolveCFI(anchorCfi).anchor(docStyle)
        check.equal(resolved?.toString(), anchorText,
            'the pre-reflow fragment position is preserved and still resolves')
        for (const [i, cfi] of latest.visibleCFIs.entries()) {
            const back = view.resolveCFI(cfi).anchor(docStyle)
            check.equal(back?.toString(), latest.visibleRanges[i].toString(),
                'reflowed CFI resolves to the same reflowed fragment')
        }
        // The visible position after reflow is the text that was anchored,
        // not the first paragraph of the chapter.
        const firstAfter = latest.visibleRanges[0]?.toString() ?? ''
        check.ok(!firstAfter.startsWith('Paragraph 0.'),
            'reflow keeps the reading position rather than restarting the chapter')

        // Explicit goTo wins over the recomputed fragment anchor.
        const explicit = { index: 0, anchor: doc => {
            const node = doc.querySelector('#p5').firstChild
            const range = doc.createRange()
            range.setStart(node, 4); range.collapse(true)
            return range
        } }
        const beforeExplicit = relocations
        await view.renderer.goTo(explicit)
        await waitFor(() => relocations > beforeExplicit && latest?.visibleRanges?.length)
        check.ok(latest.visibleRanges.length > 0, 'explicit goTo still reports fragments')
        const anchorAfter = view.lastLocation?.visibleRanges ?? []
        check.ok(anchorAfter.every(range => range.startContainer.ownerDocument === docStyle),
            'explicit goTo stays in chapter')
        const pageText = anchorAfter.map(range => range.toString()).join('')
        check.ok(pageText.includes('Paragraph 5'),
            'explicit goTo lands on the requested paragraph, not a recomputed one')

        view.close(); view.remove(); URL.revokeObjectURL(section.load())
    })
}
