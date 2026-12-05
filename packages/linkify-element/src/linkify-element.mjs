import { tokenize, Options } from 'linkifyjs';

const HTML_NODE = 1,
	TXT_NODE = 3;

/**
 * Tags that always represent a block-level boundary. A cross-inline run is
 * closed when one of these is encountered; the block's own contents are still
 * traversed so links inside paragraphs, list items, table cells, ... are
 * found as independent runs.
 */
const BLOCK_TAGS = new Set([
	'ADDRESS', 'ARTICLE', 'ASIDE', 'BLOCKQUOTE', 'CENTER', 'DD', 'DIV', 'DL', 'DT',
	'FIELDSET', 'FIGCAPTION', 'FIGURE', 'FOOTER', 'FORM', 'H1', 'H2', 'H3', 'H4',
	'H5', 'H6', 'HEADER', 'HR', 'LI', 'MAIN', 'MENU', 'NAV', 'OL', 'P', 'PRE',
	'SECTION', 'TABLE', 'TBODY', 'TFOOT', 'TD', 'TH', 'THEAD', 'TR', 'UL',
	'DETAILS', 'SUMMARY', 'DIALOG'
]);

/**
 * Void / replaced / form-control elements that never contribute flow text and
 * must break a cross-inline run without descending.
 */
const BREAK_TAGS = new Set([
	'BR', 'IMG', 'INPUT', 'AREA', 'BASE', 'COL', 'EMBED', 'LINK', 'META', 'PARAM',
	'SOURCE', 'TRACK', 'WBR', 'SELECT', 'TEXTAREA', 'BUTTON', 'OPTION', 'OPTGROUP',
	'IFRAME', 'OBJECT', 'PICTURE', 'CANVAS', 'VIDEO', 'AUDIO', 'SVG', 'MATH',
	'MAP', 'AREA'
]);

/**
 * Elements that are explicit stitching barriers even though they are inline
 * by default: existing anchors (never nest), code and script (opaque content),
 * plus style/noscript/template-like inert content. Their subtrees are left
 * untouched by the cross-inline engine.
 */
const OPAQUE_BARRIER_TAGS = new Set(['A', 'CODE', 'SCRIPT', 'STYLE', 'NOSCRIPT']);

/**
 * @param {HTMLElement} parent
 * @param {Text | HTMLElement | ChildNode} oldChild
 * @param {Array<Text | HTMLElement>} newChildren
 */
function replaceChildWithChildren(parent, oldChild, newChildren) {
	let lastNewChild = newChildren[newChildren.length - 1];
	parent.replaceChild(lastNewChild, oldChild);
	for (let i = newChildren.length - 2; i >= 0; i--) {
		parent.insertBefore(newChildren[i], lastNewChild);
		lastNewChild = newChildren[i];
	}
}

/**
 * @param {import('linkifyjs').MultiToken[]} tokens
 * @param {import('linkifyjs').Options} options
 * @param {Document} doc Document implementation
 * @returns {Array<Text | HTMLElement>}
 */
function tokensToNodes(tokens, options, doc) {
	const result = [];
	for (let i = 0; i < tokens.length; i++) {
		const token = tokens[i];
		if (token.t === 'nl' && options.get('nl2br')) {
			result.push(doc.createElement('br'));
		} else if (!token.isLink || !options.check(token)) {
			result.push(doc.createTextNode(token.toString()));
		} else {
			result.push(options.render(token));
		}
	}

	return result;
}

/**
 * Requires document.createElement
 * @param {HTMLElement | ChildNode} element
 * @param {import('linkifyjs').Options} options
 * @param {Document} doc
 * @returns {HTMLElement}
 */
function linkifyElementHelper(element, options, doc) {
	// Can the element be linkified?
	if (!element || element.nodeType !== HTML_NODE) {
		throw new Error(`Cannot linkify ${element} - Invalid DOM Node type`);
	}

	// Is this element already a link, or should its contents be ignored?
	if (
		element.tagName === 'A' ||
		options.ignoreTags.indexOf(element.tagName) >= 0 ||
		options.isIgnoredClass(element.getAttribute('class'))
	) {
		// No need to linkify
		return element;
	}

	let childElement = element.firstChild;

	while (childElement) {
		let str, tokens, nodes;

		switch (childElement.nodeType) {
			case HTML_NODE:
				linkifyElementHelper(childElement, options, doc);
				break;
			case TXT_NODE: {
				str = childElement.nodeValue;
				tokens = tokenize(str);

				if (tokens.length === 0 || (tokens.length === 1 && tokens[0].t === 'text')) {
					// No node replacement required
					break;
				}

				nodes = tokensToNodes(tokens, options, doc);

				// Swap out the current child for the set of nodes
				replaceChildWithChildren(element, childElement, nodes);

				// so that the correct sibling is selected next
				childElement = nodes[nodes.length - 1];

				break;
			}
		}

		childElement = childElement.nextSibling;
	}

	return element;
}

/**
 * @param {Document} doc The document implementaiton
 */
function getDefaultRender(doc) {
	return ({ tagName, attributes, content, eventListeners }) => {
		const link = doc.createElement(tagName);
		for (const attr in attributes) {
			link.setAttribute(attr, attributes[attr]);
		}

		if (eventListeners && link.addEventListener) {
			for (const event in eventListeners) {
				link.addEventListener(event, eventListeners[event]);
			}
		}

		link.appendChild(doc.createTextNode(content));
		return link;
	};
}

/* -------------------------------------------------------------------------- */
/* Cross-inline-node mode                                                     */
/* -------------------------------------------------------------------------- */

/**
 * Resolve a document implementation, mirroring the default entry point.
 * @param {Document | null} doc
 * @returns {Document | null}
 */
function resolveDoc(doc) {
	if (doc) {
		return doc;
	}
	try {
		return (
			(typeof document !== 'undefined' && document) ||
			(typeof window !== 'undefined' && window && window.document) ||
			(typeof global !== 'undefined' && global && global.document) ||
			null
		);
	} catch (_) {
		return null;
	}
}

/**
 * Classify an element while collecting cross-node runs.
 *
 * Returns:
 *  - `'inline'`  ordinary inline node: its text participates in the run
 *  - `'block'`  block boundary: close the run, then scan its contents fresh
 *  - `'break'`  void/separator boundary: close the run, no descent
 *  - `'skip'`    opaque barrier (existing link, code, script, configured
 *                ignore node, contenteditable=false): close the run and leave
 *                the whole subtree untouched
 *
 * @param {HTMLElement} el
 * @param {import('linkifyjs').Options} options
 * @param {Document} doc
 * @returns {'inline' | 'block' | 'break' | 'skip'}
 */
function classifyCrossElement(el, options, doc) {
	const tag = String(el.tagName || '').toUpperCase();

	if (options.ignoreTags.indexOf(tag) >= 0) {
		return 'skip';
	}

	const classNames = typeof el.getAttribute === 'function' ? el.getAttribute('class') : null;
	if (options.isIgnoredClass(classNames)) {
		return 'skip';
	}

	if (OPAQUE_BARRIER_TAGS.has(tag)) {
		return 'skip';
	}

	if (typeof el.getAttribute === 'function') {
		const contentEditable = el.getAttribute('contenteditable');
		if (contentEditable !== null && String(contentEditable).toLowerCase() === 'false') {
			return 'skip';
		}
	}

	if (BREAK_TAGS.has(tag)) {
		return 'break';
	}

	if (BLOCK_TAGS.has(tag)) {
		return 'block';
	}

	// Honor explicit layout when a real CSSOM is available (browsers). An
	// element whose computed display is not `inline` is not an ordinary
	// inline node and therefore breaks the concatenation.
	try {
		const view = doc && doc.defaultView;
		if (view && typeof view.getComputedStyle === 'function') {
			const display = view.getComputedStyle(el).display || '';
			if (display && display !== 'inline') {
				return 'block';
			}
		}
	} catch (_) {
		/* computed style unavailable; rely on the tag table */
	}

	return 'inline';
}

/**
 * Collect maximal runs of text nodes whose visible text may be concatenated
 * for link recognition. Each segment keeps a reference to its original Text
 * node and its offset inside the concatenated run string.
 *
 * @param {HTMLElement} root
 * @param {import('linkifyjs').Options} options
 * @param {Document} doc
 * @returns {Array<{ text: string, segments: Array<{ node: Text, offset: number, length: number, value: string }> }>}
 */
function collectCrossRuns(root, options, doc) {
	const runs = [];
	let current = null;

	const addTextSegment = (node) => {
		if (!current) {
			current = { text: '', segments: [] };
			runs.push(current);
		}
		const value = node.nodeValue || '';
		current.segments.push({
			node,
			offset: current.text.length,
			length: value.length,
			value,
		});
		current.text += value;
	};

	const walk = (node) => {
		const children = node.childNodes;
		for (let i = 0; i < children.length; i++) {
			const child = children[i];

			if (child.nodeType === TXT_NODE) {
				addTextSegment(child);
				continue;
			}

			if (child.nodeType !== HTML_NODE) {
				// Comments, processing instructions, ... carry no flow text.
				continue;
			}

			const decision = classifyCrossElement(child, options, doc);

			if (decision === 'inline') {
				// Ordinary inline wrapper: the run continues inside it.
				walk(child);
				continue;
			}

			// Every boundary closes the concatenation before this element.
			current = null;

			if (decision === 'block') {
				// Block containers still contain linkable rich text; scan
				// their contents as independent runs.
				walk(child);
			}

			// After a block (or any boundary) the parent's following text
			// starts a fresh run as well.
			current = null;
		}
	};

	walk(root);
	return runs;
}

/**
 * Map a [start, end) offset range in a run's concatenated string onto the
 * segments it intersects, using segment-local offsets.
 *
 * @param {{ segments: Array<{ offset: number, length: number }> }} run
 * @param {number} start
 * @param {number} end
 * @returns {Array<{ index: number, lo: number, hi: number }>}
 */
function mapRangeToSegments(run, start, end) {
	const hits = [];
	for (let i = 0; i < run.segments.length; i++) {
		const segment = run.segments[i];
		const segmentStart = segment.offset;
		const segmentEnd = segment.offset + segment.length;
		if (end <= segmentStart || start >= segmentEnd) {
			continue;
		}
		hits.push({
			index: i,
			lo: Math.max(start, segmentStart) - segmentStart,
			hi: Math.min(end, segmentEnd) - segmentStart,
		});
	}
	return hits;
}

/**
 * Build the anchor element for a token from linkify's intermediate
 * representation. Unlike the default render this leaves the anchor empty:
 * the existing (sliced) DOM nodes are moved into it so inline structure and
 * element identity are preserved.
 *
 * @param {import('linkifyjs').MultiToken} token
 * @param {import('linkifyjs').Options} options
 * @param {Document} doc
 * @returns {HTMLElement}
 */
function createCrossWrapper(token, options, doc) {
	const ir = token.render(options);
	const wrapper = doc.createElement(ir.tagName || 'a');

	const attributes = ir.attributes || {};
	for (const name of Object.keys(attributes)) {
		const value = attributes[name];
		if (value === null || value === undefined || value === false) {
			continue;
		}
		wrapper.setAttribute(name, String(value));
	}

	const eventListeners = ir.eventListeners;
	if (eventListeners && typeof wrapper.addEventListener === 'function') {
		for (const eventName of Object.keys(eventListeners)) {
			const handler = eventListeners[eventName];
			if (typeof handler === 'function') {
				wrapper.addEventListener(eventName, handler);
			}
		}
	}

	return wrapper;
}

/**
 * Deepest element that contains both nodes. When both endpoints are the same
 * text node the parent is the wrapping level.
 *
 * @param {Node} a
 * @param {Node} b
 * @returns {Node | null}
 */
function deepestCommonAncestor(a, b) {
	if (a === b) {
		return a.parentNode;
	}
	const chain = new Set();
	for (let node = a; node !== null; node = node.parentNode) {
		chain.add(node);
	}
	let ancestor = b;
	while (ancestor !== null && !chain.has(ancestor)) {
		ancestor = ancestor.parentNode;
	}
	return ancestor;
}

/**
 * Return the direct child of `ancestor` on the path to `node`.
 *
 * @param {Node} ancestor
 * @param {Node} node
 * @returns {Node | null}
 */
function childOfAncestor(ancestor, node) {
	let current = node;
	while (current !== null && current.parentNode !== ancestor) {
		current = current.parentNode;
	}
	return current;
}

/**
 * Wrap the document-order span from `start` to `end` (both fully included
 * text pieces after splitting) in `wrapper`. Existing element objects are
 * moved, never cloned, so listeners and identity survive.
 *
 * @param {Text} start
 * @param {Text} end
 * @param {HTMLElement} wrapper
 */
function wrapNodeSpan(start, end, wrapper) {
	const common = deepestCommonAncestor(start, end);
	if (!common) {
		throw new Error('linkify-element cross: could not locate a common ancestor for link range');
	}

	const firstRoot = childOfAncestor(common, start);
	const lastRoot = childOfAncestor(common, end);
	if (!firstRoot || !lastRoot) {
		throw new Error('linkify-element cross: could not map link range back to DOM nodes');
	}

	common.insertBefore(wrapper, firstRoot);

	let node = firstRoot;
	for (;;) {
		const nextSibling = node.nextSibling;
		// appendChild moves the node (and its subtree) into the anchor.
		wrapper.appendChild(node);
		if (node === lastRoot) {
			break;
		}
		node = nextSibling;
	}
}

/**
 * Tokenize one concatenated run, split its text nodes at every link edge and
 * wrap each accepted link range. Mutates `links` (handle descriptors) and
 * `splitRecords` (undo data).
 *
 * @param {{ text: string, segments: Array<object> }} run
 * @param {import('linkifyjs').Options} options
 * @param {Document} doc
 * @param {Array<{ anchor: HTMLElement, token: object, href: string, type: string, text: string }>} links
 * @param {Array<{ original: Text, originalValue: string, created: Text[] }>} splitRecords
 */
function processCrossRun(run, options, doc, links, splitRecords) {
	const tokens = tokenize(run.text);
	const ranges = [];

	for (const token of tokens) {
		if (!token.isLink || !options.check(token)) {
			continue;
		}
		const start = token.startIndex();
		const end = token.endIndex();
		if (Number.isFinite(start) && Number.isFinite(end) && end > start) {
			ranges.push({ token, start, end, hits: mapRangeToSegments(run, start, end) });
		}
	}

	if (ranges.length === 0) {
		return;
	}

	// Collect every covered local interval per segment, across all ranges.
	// Each segment is split exactly once, at every link edge, so multiple
	// links inside a single text node are handled without re-splitting.
	const intervalsBySegment = new Map();
	for (let rangeIndex = 0; rangeIndex < ranges.length; rangeIndex++) {
		for (const hit of ranges[rangeIndex].hits) {
			if (!intervalsBySegment.has(hit.index)) {
				intervalsBySegment.set(hit.index, []);
			}
			intervalsBySegment.get(hit.index).push({ lo: hit.lo, hi: hit.hi, rangeIndex });
		}
	}

	// segmentPieces[i] = Array<{ node: Text, coveredBy: number }>
	const segmentPieces = run.segments.map((segment) => [{ node: segment.node, coveredBy: -1 }]);

	for (const [segmentIndex, intervals] of intervalsBySegment) {
		const segment = run.segments[segmentIndex];
		const original = segment.node;
		const value = segment.value;

		// Cut at all interval edges so atomic pieces line up with ranges.
		const cuts = new Set([0, value.length]);
		for (const interval of intervals) {
			cuts.add(Math.max(0, Math.min(value.length, interval.lo)));
			cuts.add(Math.max(0, Math.min(value.length, interval.hi)));
		}
		const sortedCuts = Array.from(cuts).sort((a, b) => a - b);

		const pieces = [];
		const created = [];
		let reference = original;

		for (let k = 0; k < sortedCuts.length - 1; k++) {
			const pieceLo = sortedCuts[k];
			const pieceHi = sortedCuts[k + 1];
			const pieceValue = value.slice(pieceLo, pieceHi);

			// Find the range that owns this atomic interval (ranges are
			// disjoint and every edge is a cut, so containment is exact).
			let owner = -1;
			for (const interval of intervals) {
				if (interval.lo <= pieceLo && interval.hi >= pieceHi && pieceHi > pieceLo) {
					owner = interval.rangeIndex;
					break;
				}
			}

			if (k === 0) {
				// Reuse the original Text node for the first piece so its
				// object identity is preserved for undo.
				original.nodeValue = pieceValue;
				pieces.push({ node: original, coveredBy: owner });
			} else {
				const pieceNode = doc.createTextNode(pieceValue);
				original.parentNode.insertBefore(pieceNode, reference.nextSibling);
				reference = pieceNode;
				created.push(pieceNode);
				pieces.push({ node: pieceNode, coveredBy: owner });
			}
		}

		segmentPieces[segmentIndex] = pieces;
		splitRecords.push({ original, originalValue: value, created });
	}

	// Wrap each accepted range using its atomic covered text pieces as endpoints.
	for (let rangeIndex = 0; rangeIndex < ranges.length; rangeIndex++) {
		const coveredPieces = [];
		for (let i = 0; i < segmentPieces.length; i++) {
			for (const piece of segmentPieces[i]) {
				if (piece.coveredBy === rangeIndex) {
					coveredPieces.push(piece.node);
				}
			}
		}

		if (coveredPieces.length === 0) {
			continue;
		}

		const range = ranges[rangeIndex];
		const wrapper = createCrossWrapper(range.token, options, doc);
		wrapNodeSpan(coveredPieces[0], coveredPieces[coveredPieces.length - 1], wrapper);

		links.push({
			anchor: wrapper,
			token: range.token,
			href: wrapper.getAttribute('href') || range.token.toString(),
			type: range.token.t,
			text: range.token.toString(),
		});
	}
}

/**
 * Build the undo handle for a cross-inline run. Undo unwraps every anchor
 * created by this call (moving the original nodes back in place) and collapses
 * the text-node splits, restoring original node values/order. Nodes and
 * attributes added by external code in the meantime are never touched.
 *
 * @param {HTMLElement} element
 * @param {Array<object>} links
 * @param {Array<object>} splitRecords
 * @returns {{ element: HTMLElement, mode: string, links: Array<object>, undone: boolean, undo: () => object }}
 */
function createCrossHandle(element, links, splitRecords) {
	let undone = false;

	const handle = {
		element,
		mode: 'cross-inline',
		links,
		/** Whether {@link undo} has already been performed. */
		get undone() {
			return undone;
		},
		/**
		 * Remove only the links created by this run and restore the original
		 * node order and text nodes. Safe to call more than once.
		 * @returns {typeof handle}
		 */
		undo() {
			if (undone) {
				return handle;
			}
			undone = true;

			// Unwrap anchors in reverse creation order: move their children
			// back to the anchor's position, then drop the empty anchor.
			for (let i = links.length - 1; i >= 0; i--) {
				const anchor = links[i].anchor;
				if (anchor && anchor.parentNode) {
					while (anchor.firstChild) {
						anchor.parentNode.insertBefore(anchor.firstChild, anchor);
					}
					anchor.parentNode.removeChild(anchor);
				}
			}

			// Collapse text splits: restore the original Text nodes' values
			// and remove the slice nodes created for this run.
			for (const record of splitRecords) {
				record.original.nodeValue = record.originalValue;
				for (const createdNode of record.created) {
					if (createdNode.parentNode) {
						createdNode.parentNode.removeChild(createdNode);
					}
				}
			}

			return handle;
		},
	};

	return handle;
}

/**
 * Cross-inline-node linkification mode.
 *
 * Concatenates the text of maximal sequences of ordinary inline nodes
 * (e.g. `https://exa<strong>mple</strong>.org` → `https://example.org`),
 * recognizes links in the concatenated string and wraps the mapped DOM range
 * in anchors while preserving inline elements (and their listeners).
 *
 * Boundaries that stop concatenation: block elements, `br`, existing `a`,
 * `code`, `script`, `contenteditable="false"` and tags/classes configured via
 * `ignoreTags` / `ignoreClasses`.
 *
 * The returned handle exposes `links` (the created anchors with href/type) and
 * `undo()` which removes exactly this run's anchors and restores the original
 * node order and text nodes.
 *
 * @param {HTMLElement} element A DOM node to linkify
 * @param {import('linkifyjs').Opts | import('linkifyjs').Options} [opts] linkify options
 * @param {Document} [doc] (optional) document implementation, if differs from global
 * @returns {ReturnType<typeof createCrossHandle>}
 */
export function linkifyElementCross(element, opts = null, doc = null) {
	if (!element || element.nodeType !== HTML_NODE) {
		throw new Error(`Cannot linkify ${element} - Invalid DOM Node type`);
	}

	doc = resolveDoc(doc);
	if (!doc) {
		throw new Error(
			'Cannot find document implementation. ' +
				'If you are in a non-browser environment like Node.js, ' +
				'pass the document implementation as the third argument to linkifyElement.',
		);
	}

	const options = opts instanceof Options ? opts : new Options(opts, getDefaultRender(doc));

	const tag = String(element.tagName || '').toUpperCase();
	const rootIgnored =
		tag === 'A' ||
		options.ignoreTags.indexOf(tag) >= 0 ||
		options.isIgnoredClass(typeof element.getAttribute === 'function' ? element.getAttribute('class') : null);

	if (rootIgnored) {
		// Same entry guard as the per-node helper: nothing to do.
		return createCrossHandle(element, [], []);
	}

	const runs = collectCrossRuns(element, options, doc);
	const links = [];
	const splitRecords = [];

	for (const run of runs) {
		processCrossRun(run, options, doc, links, splitRecords);
	}

	return createCrossHandle(element, links, splitRecords);
}

/**
 * @param {import('linkifyjs').Opts | import('linkifyjs').Options} opts
 * @param {import('linkifyjs').Options} options
 * @returns {boolean}
 */
function crossModeRequested(opts, options) {
	const o = (options && options.o) || {};
	if (o.crossInline === true || o.crossNodes === true || o.cross === true) {
		return true;
	}
	const mode = o.mode;
	return mode === 'cross' || mode === 'cross-inline' || mode === 'crossNodes' || mode === 'cross-nodes';
}

/**
 * Recursively traverse the given DOM node, find all links in the text and
 * convert them to anchor tags.
 *
 * By default this is the original per-text-node mode. Pass
 * `{ mode: 'cross-inline' }` (or `{ crossInline: true }`) to use the
 * cross-inline-node stitching mode, which returns an undo handle instead of
 * the element.
 *
 * @param {HTMLElement} element A DOM node to linkify
 * @param {import('linkifyjs').Opts} [opts] linkify options
 * @param {Document} [doc] (optional) window.document implementation, if differs from global
 * @returns {HTMLElement | ReturnType<typeof createCrossHandle>}
 */
export default function linkifyElement(element, opts = null, doc = null) {
	doc = resolveDoc(doc);

	if (!doc) {
		throw new Error(
			'Cannot find document implementation. ' +
				'If you are in a non-browser environment like Node.js, ' +
				'pass the document implementation as the third argument to linkifyElement.',
		);
	}

	const options = opts instanceof Options ? opts : new Options(opts, getDefaultRender(doc));

	if (crossModeRequested(opts, options)) {
		return linkifyElementCross(element, options, doc);
	}

	return linkifyElementHelper(element, options, doc);
}

// Maintain reference to the recursive helper and option-normalization for use
// in linkify-jquery
linkifyElement.helper = linkifyElementHelper;
linkifyElement.getDefaultRender = getDefaultRender;
linkifyElement.cross = linkifyElementCross;
linkifyElement.crossInline = linkifyElementCross;

/**
 * @param {import('linkifyjs').Opts | import('linkifyjs').Options} opts
 * @param {Document} doc
 */
linkifyElement.normalize = (opts, doc) => new Options(opts, getDefaultRender(doc));
