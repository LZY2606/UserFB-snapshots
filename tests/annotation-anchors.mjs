// tests/annotation-anchors.mjs
//
// Runs in Chrome/Chromium via task_support/run.mjs target (see
// task_support/browser.mjs + runner.html). Exported `run(check)` drives the
// three required groups: capture, global-candidates, view-lifecycle.
//
// The first two groups exercise the serialization and joint-resolution
// rules directly (real DOM Documents via DOMParser, plus the real View CFI
// route with a stubbed renderer). The third group opens locally generated
// Blob chapters through the real Paginator + Overlayer, changes the width,
// reloads chapter Documents, and checks rebuild/removal/navigation isolation.

import { View } from '../view.js'
import { Overlayer } from '../overlayer.js'
import * as CFI from '../epubcfi.js'
import {
    buildTextStream,
    streamSpanToRange,
    rangeToStreamSpan,
    findExactHits,
    solveAnnotationGroup,
} from '../annotation-group.js'

const wait = ms => new Promise(resolve => setTimeout(resolve, ms))

const parseXhtml = body => new DOMParser().parseFromString(
    `<html xmlns="http://www.w3.org/1999/xhtml"><head><meta charset="utf-8"/></head><body>${body}</body></html>`,
    'application/xhtml+xml')

// Build a Range inside `doc` covering `needle` in the body text stream
// (the range may cross text/element node boundaries).
const streamRange = (doc, needle, occurrence = 0) => {
    const stream = buildTextStream(doc)
    let index = -1
    let from = 0
    for (let i = 0; i <= occurrence; i++) {
        index = stream.text.indexOf(needle, from)
        if (index < 0) throw new Error(`needle not found in stream: ${needle}`)
        from = index + needle.length
    }
    return streamSpanToRange(stream, index, index + needle.length, doc)
}

// Minimal Overlayer stand-in for the non-layout View state tests.
class FakeOverlayer {
    constructor() { this.map = new Map() }
    add(key) { this.map.set(key, true) }
    remove(key) { this.map.delete(key) }
    get size() { return this.map.size }
    keys() { return [...this.map.keys()] }
}

const craftedRecord = (id, order, exact, prefix = '', suffix = '') => ({
    id, body: `note ${id}`, value: 'epubcfi(/6/2)',
    anchor: { version: 1, index: 0, order, exact, prefix, suffix },
})

export async function run(check) {
    // ------------------------------------------------------------------
    // capture: stream serialization, cross-node / Element endpoints,
    // UTF-16 offsets, context windows, JSON-only records.
    // ------------------------------------------------------------------
    await check.group('capture', async () => {
        const doc = parseXhtml(`
            <p id="p1">Alpha <em>target <b>cross</b> node</em> tail</p>
            <p id="p2">Element<span> boundary</span> case</p>
            <p>${'a'.repeat(20)}AB${'b'.repeat(20)}</p>
            <p>${'😀'.repeat(8)}XY${'😀'.repeat(8)}</p>
            <p><![CDATA[CDATA_TEXT]]> after</p>
            <script>var SECRET_SCRIPT = 'script-text';</script>
            <style>.secret-style { content: 'style-text'; }</style>
        `)
        const stream = buildTextStream(doc)
        check.ok(!stream.text.includes('SECRET_SCRIPT'), 'script subtree skipped in text stream')
        check.ok(!stream.text.includes('script-text'), 'script text content skipped')
        check.ok(!stream.text.includes('secret-style') && !stream.text.includes('style-text'),
            'style subtree skipped in text stream')
        check.ok(stream.text.includes('CDATA_TEXT'), 'CDATA section text included in stream')
        check.ok(stream.text.includes('target cross node'), 'cross-element text concatenated without separators')

        const view = new View()
        view.book = { sections: [{}] }
        view.renderer = { getContents: () => [{ index: 0, doc }] }

        const em = doc.querySelector('em')
        const crossRange = doc.createRange()
        crossRange.setStart(em.firstChild, 0) // text node "target "
        crossRange.setEnd(em.lastChild, em.lastChild.nodeValue.length) // text node " node"

        const p2 = doc.getElementById('p2')
        const elementRange = doc.createRange()
        elementRange.setStart(p2, 0) // Element child boundary
        elementRange.setEnd(p2, p2.childNodes.length) // Element child boundary

        const records = view.captureAnnotationGroup(0, [
            { id: 'cd', body: 'cdata note', range: streamRange(doc, 'CDATA_TEXT') },
            { id: 'emoji', body: 'emoji note', range: streamRange(doc, 'XY') },
            { id: 'utf16', body: 'utf16 note', range: streamRange(doc, 'AB') },
            { id: 'el', body: 'element note', range: elementRange },
            { id: 'cr', body: 'cross note', range: crossRange },
        ])

        check.ok(records.length === 5, 'one record per entry')
        check.ok(records.map(r => r.id).join(',') === 'cr,el,utf16,emoji,cd',
            'records returned in body order even when entries are shuffled')
        check.ok(records.map(r => r.anchor.order).join(',') === '0,1,2,3,4',
            'order starts at zero and increments in body order')

        const byId = Object.fromEntries(records.map(r => [r.id, r]))
        check.ok(byId.cr.anchor.exact === 'target cross node',
            'range spanning text/element nodes serializes the concatenated exact text')
        check.ok(byId.el.anchor.exact === 'Element boundary case',
            'Element child-boundary endpoints serialize the full paragraph stream')
        check.ok(byId.cd.anchor.exact === 'CDATA_TEXT', 'CDATA node is captured as character data')

        check.ok(byId.utf16.anchor.prefix === 'a'.repeat(16),
            'prefix is at most 16 UTF-16 code units and keeps the immediate preceding text')
        check.ok(byId.utf16.anchor.suffix === 'b'.repeat(16),
            'suffix is at most 16 UTF-16 code units')
        check.ok(byId.emoji.anchor.prefix === '😀'.repeat(8)
            && byId.emoji.anchor.suffix === '😀'.repeat(8),
            'surrogate pairs count as two UTF-16 code units each')
        check.ok(byId.emoji.anchor.prefix.length === 16
            && [...byId.emoji.anchor.prefix].length === 8,
            'emoji context length is measured in code units not code points')
        check.ok(records.every(r => r.anchor.prefix.length <= 16 && r.anchor.suffix.length <= 16),
            'all context windows respect the 16 code-unit limit')

        check.ok(Object.keys(byId.cr).sort().join(',') === 'anchor,body,id,value',
            'record shape is exactly {id, body, value, anchor}')
        check.ok(Object.keys(byId.cr.anchor).sort().join(',') === 'exact,index,order,prefix,suffix,version',
            'anchor shape is exactly {version,index,order,exact,prefix,suffix}')
        check.ok(byId.cr.anchor.version === 1 && byId.cr.anchor.index === 0, 'anchor version and chapter index')
        check.ok(CFI.isCFI.test(byId.cr.value), 'value preserves the original CFI')

        const roundTripped = JSON.parse(JSON.stringify(records))
        check.ok(JSON.stringify(roundTripped) === JSON.stringify(records),
            'records are JSON-round-trippable')
        check.ok(!/startContainer|endContainer|nodeValue|Range\(/.test(JSON.stringify(records)),
            'serialized records contain no active Range or DOM nodes')

        const bareView = new View()
        let threw = false
        try {
            bareView.captureAnnotationGroup(0, [{ id: 'x', body: 'b', range: doc.createRange() }])
        } catch { threw = true }
        check.ok(threw, 'capture against an unloaded chapter throws instead of using a stale document')
    })

    // ------------------------------------------------------------------
    // global-candidates: exhaustive exact hits + joint optimization,
    // tie uniqueness rules, stale-CFI neutrality and performance.
    // ------------------------------------------------------------------
    await check.group('global-candidates', async () => {
        // A single excerpt with two equally scored hits is ambiguous.
        {
            const res = solveAnnotationGroup(
                [craftedRecord('tie', 0, 'SAME', 'ctx ', ' ctx')],
                'ctx SAME ctx SAME ctx')
            const r = res.get('tie')
            check.ok(r.status === 'unresolved' && r.start === null,
                'single record with two equal-score hits is unresolved')
            check.ok(r.candidateCount === 2, 'all overlapping/duplicate exact hits are candidates')
        }

        // An ordering constraint from a companion record breaks a local tie.
        {
            const text = 'DUP' + 'x'.repeat(10) + 'LATE' + 'y'.repeat(10) + 'DUP'
            const res = solveAnnotationGroup(
                [craftedRecord('r0', 0, 'DUP'), craftedRecord('r1', 1, 'LATE')], text)
            check.ok(res.get('r0').status === 'resolved' && res.get('r0').start === 0,
                'later unique record forces the early DUP candidate')
            check.ok(res.get('r1').status === 'resolved'
                && res.get('r1').start === text.indexOf('LATE'), 'constraining companion is resolved')
        }

        // Global tie: two symmetric optimal matchings move both records.
        {
            const res = solveAnnotationGroup(
                [craftedRecord('a', 0, 'A'), craftedRecord('b', 1, 'B')],
                'A11111B22222A33333B')
            check.ok(res.get('a').status === 'unresolved', 'record A differs across optimal plans')
            check.ok(res.get('b').status === 'unresolved', 'record B differs across optimal plans')
        }

        // A locally unique hit may be dropped to keep two later records.
        {
            const text = 'Q1' + 'x'.repeat(5) + 'Q2' + 'y'.repeat(5) + 'Z'
            const res = solveAnnotationGroup([
                craftedRecord('r0', 0, 'Z'),
                craftedRecord('r1', 1, 'Q1'),
                craftedRecord('r2', 2, 'Q2'),
            ], text)
            check.ok(res.get('r0').status === 'unresolved',
                'local-unique record is excluded when assigning it lowers the count')
            check.ok(res.get('r1').status === 'resolved' && res.get('r2').status === 'resolved',
                'the two later records form the maximum-count plan')
        }

        // Missing quote: keep the note, do not fabricate a location.
        {
            const res = solveAnnotationGroup(
                [craftedRecord('gone', 0, 'GONE'), craftedRecord('ok', 1, 'Q1')],
                'Q1 present in the chapter')
            check.ok(res.get('gone').status === 'unresolved'
                && res.get('gone').resolvedCFI === undefined && res.get('gone').end === null,
                'vanished exact text yields unresolved with null span')
            check.ok(res.get('ok').status === 'resolved', 'other records in the group still solve')
        }

        check.ok(findExactHits('aaaa', 'aa').length === 3,
            'overlapping exact hits are all returned')

        // Stale but still structurally resolvable CFI must not add score or
        // automatically select the old position for a repeated quote.
        {
            const doc = parseXhtml(
                '<p>Before context A <em>DUP</em> after A.</p>'
                + '<p>Other paragraph with context B <em>DUP</em> after B.</p>')
            const stream = buildTextStream(doc)
            const hits = findExactHits(stream.text, 'DUP')
            check.ok(hits.length === 2, 'stale-CFI fixture has two exact DUP hits')

            const view = new View()
            view.book = { sections: [{}] }
            const fakeOverlayer = new FakeOverlayer()
            view.renderer = { getContents: () => [{ index: 0, doc, overlayer: fakeOverlayer }] }
            view.addEventListener('draw-annotation', e => e.detail.draw(() => ({})))

            const staleRange = streamSpanToRange(stream, hits[1].start, hits[1].end, doc)
            const staleCFI = view.getCFI(0, staleRange)
            const staleAnchorRange = view.resolveCFI(staleCFI).anchor(doc)
            const staleSpan = rangeToStreamSpan(stream, staleAnchorRange)
            check.ok(staleSpan.start === hits[1].start,
                'the original CFI still resolves structurally to the old (second) position')

            const first = hits[0]
            const record = {
                id: 'dup', body: 'repeated quote note', value: staleCFI,
                anchor: {
                    version: 1, index: 0, order: 0, exact: 'DUP',
                    prefix: stream.text.slice(Math.max(0, first.start - 16), first.start),
                    suffix: stream.text.slice(first.end, first.end + 16),
                },
            }
            const snapshot = await view.setAnnotationGroup([record])
            check.ok(snapshot[0].status === 'resolved', 'context resolves the duplicate')
            check.ok(snapshot[0].resolvedCFI !== staleCFI,
                'a new CFI is produced instead of trusting the stale one')
            const newSpan = rangeToStreamSpan(
                stream, view.resolveCFI(snapshot[0].resolvedCFI).anchor(doc))
            check.ok(newSpan.start === hits[0].start,
                'restored candidate is the context-matched first hit, not the CFI-favored one')
            const solved = solveAnnotationGroup([record], stream.text).get('dup')
            check.ok(solved.start === hits[0].start && solved.score > 0,
                'context score alone chooses the candidate; CFI has no extra weight')
            check.ok(fakeOverlayer.keys().join(',') === 'dup',
                'resolved record is handed to the overlayer under its id')
        }

        // Performance: 200 records, 4000 candidates total must finish quickly.
        {
            const records = []
            const parts = []
            for (let i = 0; i < 200; i++) {
                const token = `T${String(i).padStart(3, '0')}Z`
                for (let j = 0; j < 20; j++) parts.push(token, ' ')
                records.push(craftedRecord(`n${i}`, i, token))
            }
            const text = parts.join('')
            const started = performance.now()
            const result = solveAnnotationGroup(records, text)
            const elapsed = performance.now() - started
            let totalCandidates = 0
            for (const value of result.values()) totalCandidates += value.candidateCount
            check.ok(totalCandidates === 4000, 'performance fixture has 4000 candidates')
            check.ok(elapsed < 3000, `joint solve stays fast at scale (${elapsed.toFixed(0)}ms)`)
            check.ok(result.size === 200, 'all 200 records receive a determination')
        }
    })

    // ------------------------------------------------------------------
    // view-lifecycle: real Paginator + Overlayer with locally generated
    // chapters, width change, Document reloads, joint re-solving, rebuild
    // line removal, navigation isolation, deletion and legacy paths.
    // ------------------------------------------------------------------
    await check.group('view-lifecycle', async () => {
        const waitForLayout = () => wait(180)

        // Variant 0: the captured chapter. QUOTEMARK is split across an
        // inline element boundary but is a single stream excerpt.
        const chapter0 = () => `<!doctype html><html><head><meta charset="utf-8">
<style>body{font:16px/1.7 Georgia,serif;margin:14px} p{margin:0 0 14px}</style></head>
<body>
<p id="p0">OPENING_MARKER sits at the start of the chapter, before the notes.</p>
<p id="p1">At the gate the crier read <em class="q">QUOTE<span class="inner">MARK</span></em> aloud to the crowd.</p>
<p id="p2">The square waited in silence while the bells settled.</p>
<p id="p3"><strong>CLOSING_MARKER</strong> ends the first day of the story.</p>
</body></html>`

        // Variant 1: text inserted before paragraphs; the quote is now a
        // repeated, equally-contexted pair (one split across tags, one
        // merged) so the Q record becomes globally ambiguous.
        const chapterAmbiguous = () => `<!doctype html><html><head><meta charset="utf-8">
<style>body{font:16px/1.7 Georgia,serif;margin:14px} p{margin:0 0 14px}</style></head>
<body>
<p id="p0">OPENING_MARKER sits at the start of the chapter, before the notes.</p>
<p id="inserted">A whole new paragraph was inserted before the old passages, adding stream text.</p>
<p id="q1">${'X'.repeat(16)} <em>QUOTE<span>MARK</span></em> ${'Y'.repeat(16)}</p>
<p id="q2">${'X'.repeat(16)} QUOTEMARK ${'Y'.repeat(16)}</p>
<p id="p3"><strong>CLOSING_MARKER</strong> ends the first day of the story.</p>
</body></html>`

        // Variant 2: the repeated quote is re-determined because one hit
        // carries the exact saved prefix/suffix context (and a fresh tag
        // split); the other keeps the neutral X/Y context.
        const chapterRedetermined = (qPrefix, qSuffix) => `<!doctype html><html><head><meta charset="utf-8">
<style>body{font:16px/1.7 Georgia,serif;margin:14px} p{margin:0 0 14px}</style></head>
<body>
<p id="p0">OPENING_MARKER sits at the start of the chapter, before the notes.</p>
<p id="qLoser">${'X'.repeat(16)} QUOTEMARK ${'Y'.repeat(16)}</p>
<p id="qWinner">${qPrefix}<em>QUOTE<span>MARK</span></em>${qSuffix}</p>
<p id="p3"><strong>CLOSING_MARKER</strong> ends the first day of the story.</p>
</body></html>`

        // Variant 3: the quoted text has vanished (chapter regenerated).
        const chapterMissing = () => `<!doctype html><html><head><meta charset="utf-8">
<style>body{font:16px/1.7 Georgia,serif;margin:14px} p{margin:0 0 14px}</style></head>
<body>
<p id="p0">OPENING_MARKER sits at the start of the chapter, before the notes.</p>
<p id="p1">At the gate the crier read a changed line that no longer matches.</p>
<p id="p2">The square waited in silence while the bells settled.</p>
<p id="p3"><strong>CLOSING_MARKER</strong> ends the first day of the story.</p>
</body></html>`

        const chapterSecond = () => `<!doctype html><html><head><meta charset="utf-8"></head>
<body><p>Second chapter used only to force the first chapter to rebuild.</p></body></html>`

        let currentHTML = chapter0()
        const urls = []
        const makeURL = html => {
            const url = URL.createObjectURL(new Blob([html], { type: 'text/html' }))
            urls.push(url)
            return url
        }
        const book = {
            metadata: { language: 'en' },
            toc: [],
            sections: [
                {
                    id: 'chapter-0', size: 900,
                    load: () => makeURL(currentHTML),
                    unload() {},
                    createDocument: () => new DOMParser().parseFromString(currentHTML, 'text/html'),
                },
                {
                    id: 'chapter-1', size: 900,
                    load: () => makeURL(chapterSecond()),
                    unload() {},
                },
            ],
            splitTOCHref: href => [href, null],
            getTOCFragment: (doc, id) => doc.getElementById(id),
        }

        const view = new View()
        document.body.append(view)
        view.style.width = '760px'
        view.style.height = '460px'

        const drawEvents = []
        const addedKeys = []
        const originalOverlayerAdd = Overlayer.prototype.add
        Overlayer.prototype.add = function (key, ...rest) {
            addedKeys.push(key)
            return originalOverlayerAdd.call(this, key, ...rest)
        }
        view.addEventListener('draw-annotation', e => {
            drawEvents.push({
                id: e.detail.annotation?.id ?? null,
                doc: e.detail.doc,
                rangeDoc: e.detail.range?.startContainer?.ownerDocument ?? null,
                text: e.detail.range?.toString() ?? '',
            })
            e.detail.draw(Overlayer.highlight, { color: '#e8b84b' })
        })

        const goToTargets = []
        const rawGoTo = view.goTo.bind(view)
        view.goTo = async target => {
            goToTargets.push(target)
            return rawGoTo(target)
        }

        try {
            await view.open(book)
            await view.goTo(0)
            await waitForLayout()

            check.ok(view.renderer?.tagName === 'FOLIATE-PAGINATOR', 'real Paginator renderer created')
            let content = view.renderer.getContents()[0]
            check.ok(content && content.overlayer instanceof Overlayer && content.doc,
                'real Overlayer and loaded chapter Document available')
            check.ok(content.doc.getElementById('p1')?.textContent.includes('QUOTEMARK'),
                'locally generated chapter rendered by the actual paginator')

            // Capture the ordered group from the current Document.
            const doc0 = content.doc
            const records = view.captureAnnotationGroup(0, [
                { id: 'nQ', body: '笔记 Q：重复引文', range: streamRange(doc0, 'QUOTEMARK') },
                { id: 'nB', body: '笔记 B：结尾标记', range: streamRange(doc0, 'CLOSING_MARKER') },
                { id: 'nA', body: '笔记 A：开篇标记', range: streamRange(doc0, 'OPENING_MARKER') },
            ])
            check.ok(records.map(r => r.id).join(',') === 'nA,nQ,nB',
                'lifecycle group captured in body order nA,nQ,nB')
            check.ok(records.map(r => r.anchor.order).join(',') === '0,1,2', 'orders 0..2')
            const qAnchor = records.find(r => r.id === 'nQ').anchor
            check.ok(qAnchor.exact === 'QUOTEMARK' && qAnchor.prefix.length === 16 && qAnchor.suffix.length === 16,
                'Q anchor carries full 16-unit context windows from the split-tag capture')

            const snapshot0 = await view.setAnnotationGroup(records)
            check.ok(snapshot0.every(r => r.status === 'resolved' && r.resolvedCFI),
                'initial unchanged chapter resolves all three notes')
            check.ok(snapshot0.find(r => r.id === 'nQ').resolvedCFI
                === records.find(r => r.id === 'nQ').value,
                'unchanged DOM split/merge keeps the same CFI content range')
            content = view.renderer.getContents()[0]
            check.ok(content.overlayer.element.childElementCount === 3,
                'Overlayer.highlight draws three example highlights')
            const initialDraws = drawEvents.filter(e => ['nA', 'nQ', 'nB'].includes(e.id))
            check.ok(initialDraws.length === 3 && initialDraws.every(e => e.rangeDoc === doc0),
                'draw events carry current-Document ranges for all notes')
            check.ok(initialDraws.find(e => e.id === 'nQ').text === 'QUOTEMARK',
                'Q highlight range text is the split-node concatenation')

            // Pure layout change: width changed, same Document and ranges stay valid.
            view.style.width = '520px'
            await waitForLayout()
            content = view.renderer.getContents()[0]
            const snapshotAfterResize = view.getAnnotationGroup()
            check.ok(snapshotAfterResize.every(r => r.status === 'resolved'),
                'width/column re-layout does not change determinations')
            check.ok(content.overlayer.element.childElementCount === 3,
                'highlights survive width change and are redrawn by the Overlayer')
            check.ok(content.overlayer.element.querySelectorAll('rect').length > 0,
                'redrawn highlight SVG rects have layout rects')

            // Reload chapter Document into the ambiguous regeneration.
            const drawsBeforeAmbiguous = drawEvents.length
            currentHTML = chapterAmbiguous()
            await view.goTo(1)
            await wait(60)
            await view.goTo(0)
            await waitForLayout()
            content = view.renderer.getContents()[0]
            const ambiguousSnap = view.getAnnotationGroup()
            const qAmbiguous = ambiguousSnap.find(r => r.id === 'nQ')
            const aAmbiguous = ambiguousSnap.find(r => r.id === 'nA')
            const bAmbiguous = ambiguousSnap.find(r => r.id === 'nB')
            check.ok(qAmbiguous.status === 'unresolved' && qAmbiguous.resolvedCFI === null,
                'duplicate equal-context regeneration makes Q ambiguous and unresolved')
            check.ok(aAmbiguous.status === 'resolved' && bAmbiguous.status === 'resolved',
                'ordering companions A and B stay resolved')
            check.ok(content.overlayer.element.childElementCount === 2,
                'ambiguous Q line is removed on rebuild; A/B lines remain (rebuild 撤线)')
            const ambiguousDraws = drawEvents.slice(drawsBeforeAmbiguous)
            check.ok(ambiguousDraws.length === 2
                && ambiguousDraws.every(e => e.rangeDoc === content.doc),
                'post-rebuild draws use the new Document; no detached Range survives')

            // Navigation isolation: unresolved Q never navigates or emits;
            // resolved A navigates to its new CFI and emits its range.
            goToTargets.length = 0
            const shown = []
            const onShow = e => shown.push(e.detail)
            view.addEventListener('show-annotation', onShow)
            const unresolvedReturn = await view.showAnnotation({ id: 'nQ' })
            check.ok(unresolvedReturn === false, 'showAnnotation returns false for unresolved Q')
            check.ok(goToTargets.length === 0 && shown.length === 0,
                'unresolved note triggers no navigation and no show event')
            const resolvedReturn = await view.showAnnotation({ id: 'nA' })
            check.ok(resolvedReturn === true, 'showAnnotation returns true for resolved A')
            check.ok(goToTargets.length === 1
                && goToTargets[0] === aAmbiguous.resolvedCFI,
                'resolved note navigates to the freshly solved CFI')
            check.ok(shown.length === 1 && shown[0].value === 'nA'
                && shown[0].range?.toString().includes('OPENING_MARKER'),
                'show event exposes the current Document range for the note id')
            view.removeEventListener('show-annotation', onShow)

            // Reload again into the re-determined regeneration with context.
            const drawsBeforeRedetermined = drawEvents.length
            currentHTML = chapterRedetermined(qAnchor.prefix, qAnchor.suffix)
            await view.goTo(1)
            await wait(60)
            await view.goTo(0)
            await waitForLayout()
            content = view.renderer.getContents()[0]
            const redetSnap = view.getAnnotationGroup()
            const qRedet = redetSnap.find(r => r.id === 'nQ')
            check.ok(qRedet.status === 'resolved' && !!qRedet.resolvedCFI,
                'matching saved context re-determines Q after another Document reload')
            check.ok(content.overlayer.element.childElementCount === 3,
                'Q highlight reappears with the new CFI (ambiguous -> determined)')
            const redetDraws = drawEvents.slice(drawsBeforeRedetermined)
            check.ok(redetDraws.some(e => e.id === 'nQ' && e.rangeDoc === content.doc),
                'Q is redrawn against the latest Document')
            const redetStream = buildTextStream(content.doc)
            const expectedQ = solveAnnotationGroup(records, redetStream.text).get('nQ')
            const qRange = view.resolveCFI(qRedet.resolvedCFI).anchor(content.doc)
            const qSpan = rangeToStreamSpan(redetStream, qRange)
            check.ok(expectedQ.status === 'resolved' && qSpan.start === expectedQ.start,
                'new CFI range lands on the globally/contextually chosen Q position')

            // Reload into the missing-quote regeneration.
            currentHTML = chapterMissing()
            await view.goTo(1)
            await wait(60)
            await view.goTo(0)
            await waitForLayout()
            content = view.renderer.getContents()[0]
            const missingSnap = view.getAnnotationGroup()
            check.ok(missingSnap.find(r => r.id === 'nQ').status === 'unresolved',
                'vanished quote keeps the note but is not located')
            check.ok(missingSnap.filter(r => r.status === 'resolved').length === 2,
                'A and B remain resolved when Q text disappears')
            check.ok(content.overlayer.element.childElementCount === 2,
                'missing Q has no line while A/B stay drawn')

            // deleteAnnotation removes the id and recomputes the rest.
            await view.deleteAnnotation({ id: 'nA' })
            await wait(60)
            content = view.renderer.getContents()[0]
            const afterDelete = view.getAnnotationGroup()
            check.ok(afterDelete.length === 2 && !afterDelete.some(r => r.id === 'nA'),
                'deleteAnnotation removes nA from the group records')
            check.ok(afterDelete.find(r => r.id === 'nB').status === 'resolved'
                && afterDelete.find(r => r.id === 'nQ').status === 'unresolved',
                'remaining records are recomputed after deletion')
            check.ok(content.overlayer.element.childElementCount === 1,
                'deletion recomputes overlays: only nB line remains')

            // setAnnotationGroup([]) clears every group overlay.
            await view.setAnnotationGroup([])
            await wait(60)
            content = view.renderer.getContents()[0]
            check.ok(view.getAnnotationGroup().length === 0, 'empty group snapshot')
            check.ok(content.overlayer.element.childElementCount === 0,
                'setAnnotationGroup([]) clears all group highlights')

            // Legacy CFI annotations (no anchor) keep the original behavior.
            const legacyRange = streamRange(content.doc, 'start of the chapter')
            const legacyCFI = view.getCFI(0, legacyRange)
            await view.addAnnotation({ value: legacyCFI })
            await wait(60)
            content = view.renderer.getContents()[0]
            check.ok(content.overlayer.element.childElementCount === 1
                && addedKeys.includes(legacyCFI), 'legacy CFI annotation still draws under its CFI key')
            await view.deleteAnnotation({ value: legacyCFI })
            await wait(60)
            content = view.renderer.getContents()[0]
            check.ok(content.overlayer.element.childElementCount === 0,
                'legacy CFI deletion still removes its overlay')

            // foliate-search markers keep the original search-prefix path.
            {
                const iterator = view.search({ query: 'OPENING_MARKER', index: 0, draw: Overlayer.outline })
                for await (const _result of iterator) { /* drain results */ }
                // addAnnotation for search items is fire-and-forget; let its
                // CFI resolution microtasks reach the Overlayer.
                await wait(150)
                const searchKey = addedKeys.filter(k =>
                    typeof k === 'string' && k.startsWith('foliate-search:')).at(-1)
                check.ok(typeof searchKey === 'string' && searchKey.startsWith('foliate-search:'),
                    'foliate-search: markers still go through the search annotation path')
                content = view.renderer.getContents()[0]
                check.ok(content.overlayer.element.childElementCount >= 1,
                    'search marker is drawn by the real Overlayer')
                await view.deleteAnnotation({ value: searchKey })
                await wait(100)
                content = view.renderer.getContents()[0]
                check.ok(content.overlayer.element.childElementCount === 0,
                    'search marker deletion removes its overlay')
            }
        } finally {
            Overlayer.prototype.add = originalOverlayerAdd
            try { view.close() } catch { /* already torn down */ }
            view.remove()
            for (const url of urls) URL.revokeObjectURL(url)
        }
    })
}
