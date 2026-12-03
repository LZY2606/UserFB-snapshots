// Ordered, body-ordered annotation groups with stable anchor records.
//
// The text stream is the concatenation of every Text and CDATA node in the
// document body in DOM order. Script and style subtrees are skipped entirely;
// no paragraph separators are inserted and whitespace is not folded. All
// offsets are UTF-16 code unit indices (the same units used by JS strings
// and by DOM Range offsets on character data).
//
// Restoration is a joint optimization over the whole group: every record may
// be skipped, assigned candidates must follow `order` and must not overlap
// (the previous candidate's end may equal the next candidate's start). The
// objective is lexicographic: maximize the number of assigned records, then
// the total context score. A record is resolved only when every optimal
// plan assigns it to the same start/end position.

export const CONTEXT_LIMIT = 16
export const ANCHOR_VERSION = 1

const ELEMENT_NODE = 1
const TEXT_NODE = 3
const CDATA_SECTION_NODE = 4

const ZERO_TUPLE = { count: 0, score: 0 }

const addTuple = (a, b) => ({ count: a.count + b.count, score: a.score + b.score })
const compareTuple = (a, b) => {
    a ??= ZERO_TUPLE
    b ??= ZERO_TUPLE
    return a.count !== b.count ? (a.count < b.count ? -1 : 1)
        : a.score !== b.score ? (a.score < b.score ? -1 : 1) : 0
}
const maxTuple = (a, b) => (compareTuple(a, b) >= 0 ? (a ?? b) : b)

const isSkippedElement = node => {
    if (node?.nodeType !== ELEMENT_NODE) return false
    const name = (node.localName || node.tagName || '').toLowerCase()
    return name === 'script' || name === 'style'
}

const isCharacterData = node =>
    node?.nodeType === TEXT_NODE || node?.nodeType === CDATA_SECTION_NODE

const isWithin = (ancestor, node) => {
    let current = node
    while (current) {
        if (current === ancestor) return true
        current = current.parentNode
    }
    return false
}

// Total length (UTF-16 units) of the accepted text inside a subtree.
const subtreeStreamLength = node => {
    if (isCharacterData(node)) return (node.nodeValue ?? '').length
    let length = 0
    for (const child of node.childNodes ?? []) {
        if (child.nodeType === ELEMENT_NODE) {
            if (isSkippedElement(child)) continue
            length += subtreeStreamLength(child)
        } else if (isCharacterData(child)) {
            length += (child.nodeValue ?? '').length
        }
    }
    return length
}

// Build the body text stream together with the character-data segments that
// make it up. Segments are contiguous in the concatenated string.
export function buildTextStream(root) {
    const segments = []
    const byNode = new Map()
    let text = ''

    const walk = node => {
        for (const child of node.childNodes ?? []) {
            if (child.nodeType === ELEMENT_NODE) {
                if (isSkippedElement(child)) continue
                walk(child)
            } else if (isCharacterData(child)) {
                const value = child.nodeValue ?? ''
                const start = text.length
                text += value
                const segment = { node: child, start, end: text.length }
                segments.push(segment)
                byNode.set(child, segment)
            }
        }
    }

    const body = root?.body
        ?? (root?.getElementsByTagName ? root.getElementsByTagName('body')[0] : null)
        ?? (root?.nodeType === ELEMENT_NODE ? root : root?.documentElement)
    if (body) walk(body)

    return { text, segments, byNode }
}

// Map a DOM boundary point (a Range start/end container + offset) to an
// offset in the text stream. Character-data containers map directly;
// Element containers use the child boundary and the accepted text lengths
// of the children before the boundary.
const pointToStreamOffset = (stream, node, offset) => {
    if (isCharacterData(node)) {
        const segment = stream.byNode.get(node)
        if (!segment) return null // character data inside a skipped subtree
        return segment.start + Math.max(0, Math.min(offset, (node.nodeValue ?? '').length))
    }
    if (node?.nodeType === ELEMENT_NODE) {
        let before = 0
        const children = node.childNodes ?? []
        for (let i = 0; i < offset && i < children.length; i++) {
            const child = children[i]
            if (child.nodeType === ELEMENT_NODE && isSkippedElement(child)) continue
            before += subtreeStreamLength(child)
        }
        let base = null
        for (const segment of stream.segments) {
            if (isWithin(node, segment.node)) { base = segment.start; break }
        }
        if (base === null) return null
        return base + before
    }
    return null
}

// Convert a live Range (from the chapter's current Document) into a stream
// span. Only plain offsets are returned; the Range itself is never retained.
export function rangeToStreamSpan(stream, range) {
    const start = pointToStreamOffset(stream, range.startContainer, range.startOffset)
    const end = pointToStreamOffset(stream, range.endContainer, range.endOffset)
    if (start === null || end === null)
        throw new Error('Annotation range endpoint is outside the annotation text stream')
    if (end <= start)
        throw new Error('Annotation range must be non-empty and ordered')
    return { start, end }
}

// Map a stream offset back to a DOM boundary point on character data. At a
// segment boundary the start endpoint prefers the following text node while
// the end endpoint prefers the preceding one, so the resulting Range covers
// exactly the stream span.
const offsetToPoint = (stream, offset, isStart) => {
    const { segments } = stream
    if (!segments.length) throw new Error('Annotation text stream is empty')
    if (offset <= 0) return { node: segments[0].node, offset: 0 }
    const last = segments[segments.length - 1]
    if (offset >= last.end)
        return { node: last.node, offset: (last.node.nodeValue ?? '').length }
    for (const segment of segments) {
        if (offset > segment.start && offset < segment.end)
            return { node: segment.node, offset: offset - segment.start }
        if (offset === segment.start)
            return { node: segment.node, offset: 0 }
        if (offset === segment.end && !isStart)
            return { node: segment.node, offset: (segment.node.nodeValue ?? '').length }
    }
    // Start endpoint exactly on an internal boundary: the loop skipped the
    // preceding segment's end and reaches the following segment's start.
    for (const segment of segments) {
        if (offset === segment.start) return { node: segment.node, offset: 0 }
    }
    return { node: last.node, offset: (last.node.nodeValue ?? '').length }
}

// Build a current-Document Range for a resolved stream span.
export function streamSpanToRange(stream, start, end, doc) {
    const range = doc.createRange()
    const startPoint = offsetToPoint(stream, start, true)
    const endPoint = offsetToPoint(stream, end, false)
    range.setStart(startPoint.node, startPoint.offset)
    range.setEnd(endPoint.node, endPoint.offset)
    return range
}

// All exact occurrences of `exact` in the stream, including overlapping hits.
export function findExactHits(text, exact) {
    const hits = []
    if (!exact) return hits
    let from = 0
    for (;;) {
        const start = text.indexOf(exact, from)
        if (start === -1) break
        hits.push({ start, end: start + exact.length })
        from = start + 1
    }
    return hits
}

// Context score: longest common suffix of the saved prefix and the text
// before the candidate, plus longest common prefix of the saved suffix and
// the text after the candidate. Comparison is per UTF-16 code unit.
export function contextScore(prefix, suffix, text, start, end) {
    let prefixScore = 0
    const prefixLimit = Math.min(prefix.length, start)
    while (prefixScore < prefixLimit
        && prefix[prefix.length - 1 - prefixScore] === text[start - 1 - prefixScore])
        prefixScore++

    let suffixScore = 0
    const suffixLimit = Math.min(suffix.length, text.length - end)
    while (suffixScore < suffixLimit
        && suffix[suffixScore] === text[end + suffixScore])
        suffixScore++

    return prefixScore + suffixScore
}

// Fenwick tree over ascending coordinates answering a suffix maximum
// (largest tuple value among entries whose coordinate is >= the query).
class SuffixMaxTree {
    constructor(coordinates) {
        this.coords = [...new Set(coordinates)].sort((a, b) => a - b)
        this.size = this.coords.length
        this.tree = new Array(this.size + 1).fill(null)
    }
    lowerBound(value) {
        let lo = 0, hi = this.coords.length
        while (lo < hi) {
            const mid = (lo + hi) >> 1
            if (this.coords[mid] < value) lo = mid + 1
            else hi = mid
        }
        return lo
    }
    update(coordinate, value) {
        const rank = this.lowerBound(coordinate)
        let index = this.size - rank // reversed 1-based Fenwick index
        for (; index <= this.size; index += index & -index)
            this.tree[index] = maxTuple(this.tree[index], value)
    }
    querySuffix(value) {
        const rank = this.lowerBound(value)
        let index = this.size - rank
        let result = ZERO_TUPLE
        for (; index > 0; index -= index & -index)
            result = maxTuple(result, this.tree[index])
        return result
    }
}

const maxOfGroup = (groups, values, indices) => {
    let result = ZERO_TUPLE
    for (const k of indices) result = maxTuple(result, values[k])
    return result
}

// Jointly solve a group of anchor records against one chapter text stream.
//
// `records` are the JSON-serializable group records (each with `id` and
// `anchor`). Returns a Map from record id to
// `{ status, start, end, score, candidateCount }`. `start`/`end` are stream
// offsets for resolved records and null otherwise.
export function solveAnnotationGroup(records, text) {
    const ordered = [...records].sort((a, b) =>
        (a.anchor?.order ?? 0) - (b.anchor?.order ?? 0))
    const recordCount = ordered.length

    // Flatten candidates in record order so candidate indices of each record
    // form a contiguous group.
    const candidates = []
    const groups = []
    ordered.forEach((record, recordIndex) => {
        const anchor = record.anchor ?? {}
        const hits = findExactHits(text, anchor.exact ?? '')
        const indices = []
        for (const hit of hits) {
            const score = contextScore(
                anchor.prefix ?? '', anchor.suffix ?? '', text, hit.start, hit.end)
            indices.push(candidates.length)
            candidates.push({
                record: recordIndex,
                id: record.id,
                start: hit.start,
                end: hit.end,
                score,
            })
        }
        groups.push(indices)
    })

    const candidateCount = candidates.length

    // Forward DP: dp[k] is the best (assigned count, context score) of a
    // plan ending with candidate k as its last assignment.
    const dp = new Array(candidateCount)
    for (let k = 0; k < candidateCount; k++) {
        const current = candidates[k]
        let bestBefore = ZERO_TUPLE
        for (let l = 0; l < k; l++) {
            const previous = candidates[l]
            if (previous.record >= current.record) continue // earlier record only
            if (previous.end <= current.start && compareTuple(dp[l], bestBefore) > 0)
                bestBefore = dp[l]
        }
        dp[k] = addTuple(bestBefore, { count: 1, score: current.score })
    }

    // Backward DP: bdp[k] is the best plan starting with candidate k;
    // tail[k] is the best extension after k (excluding k itself).
    const bdp = new Array(candidateCount)
    const tail = new Array(candidateCount)
    for (let k = candidateCount - 1; k >= 0; k--) {
        const current = candidates[k]
        let bestAfter = ZERO_TUPLE
        for (let l = k + 1; l < candidateCount; l++) {
            const next = candidates[l]
            if (next.record <= current.record) continue // later record only
            if (current.end <= next.start && compareTuple(bdp[l], bestAfter) > 0)
                bestAfter = bdp[l]
        }
        tail[k] = bestAfter
        bdp[k] = addTuple(bestAfter, { count: 1, score: current.score })
    }

    let optimum = ZERO_TUPLE
    for (const value of dp) optimum = maxTuple(optimum, value)

    // Best plan value that contains candidate k.
    const bestWith = k => addTuple(dp[k], tail[k])

    // Best plan value when record i is skipped entirely. Prefix/suffix group
    // maxima plus the best compatible pair crossing the skipped group.
    const prefixBest = new Array(recordCount + 1).fill(ZERO_TUPLE)
    for (let i = 0; i < recordCount; i++)
        prefixBest[i + 1] = maxTuple(prefixBest[i], maxOfGroup(groups, dp, groups[i]))

    const suffixBest = new Array(recordCount + 1).fill(ZERO_TUPLE)
    for (let i = recordCount - 1; i >= 0; i--)
        suffixBest[i] = maxTuple(suffixBest[i + 1], maxOfGroup(groups, bdp, groups[i]))

    const skipBest = new Array(recordCount).fill(ZERO_TUPLE)
    const suffixTree = new SuffixMaxTree(candidates.map(c => c.start))
    for (let i = recordCount - 1; i >= 0; i--) {
        // The tree holds candidates of records i+1..end (added during the
        // reverse sweep after each previous iteration).
        let crossing = ZERO_TUPLE
        for (let j = 0; j < i; j++) {
            for (const a of groups[j]) {
                const bestSuffix = suffixTree.querySuffix(candidates[a].end)
                if (compareTuple(bestSuffix, ZERO_TUPLE) > 0)
                    crossing = maxTuple(crossing, addTuple(dp[a], bestSuffix))
            }
        }
        skipBest[i] = maxTuple(
            maxTuple(prefixBest[i], suffixBest[i + 1]), crossing)
        for (const k of groups[i])
            suffixTree.update(candidates[k].start, bdp[k])
    }

    const results = new Map()
    ordered.forEach((record, i) => {
        const optimalCandidates = groups[i].filter(k =>
            compareTuple(bestWith(k), optimum) === 0)
        // Resolved only when exactly one position is used by any optimal
        // plan and no optimal plan skips this record.
        const resolved = optimalCandidates.length === 1
            && compareTuple(skipBest[i], optimum) < 0
        if (resolved) {
            const chosen = candidates[optimalCandidates[0]]
            results.set(record.id, {
                status: 'resolved',
                start: chosen.start,
                end: chosen.end,
                score: chosen.score,
                candidateCount: groups[i].length,
            })
        } else {
            results.set(record.id, {
                status: 'unresolved',
                start: null,
                end: null,
                score: null,
                candidateCount: groups[i].length,
            })
        }
    })
    return results
}
