/**
 * Source-to-paginated-DOM location mapping for Previewer.
 *
 * The pagination pipeline clones the annotated source tree into page
 * wrappers. Every cloned element keeps the source `data-ref` UUID (and the
 * original `id` is kept on the first, body-flow clones; rebuilt continuation
 * clones and table-header copies keep it as `data-id`). A source Text node
 * that is split across pages becomes several rendered Text nodes: the prefix
 * stays in the first clone (with an optional hyphen glyph appended by the
 * breaker) and the exact suffixes appear in rebuilt clones on later pages.
 *
 * This module reconstructs the correspondence structurally (data-ref chain
 * plus sibling order), never by searching for a string match in the whole
 * document, so identical strings in body text and repeated table headers can
 * never be confused.
 *
 * The offset space is the concatenation of the Text nodes inside the queried
 * source element in document order, counted in UTF-16 code units (the same
 * counting as `String.prototype.length`). CSS generated content is not part
 * of the source tree and is therefore excluded.
 */

const DEFAULT_HYPHEN_GLYPH = "‑";

/**
 * Finds the element carrying the given original `id` in the parsed source
 * root. Ids are unique in the source content.
 *
 * @param {Node} sourceRoot - Parsed source fragment or element.
 * @param {string} id - Original element id.
 * @returns {Element|null}
 */
export function findSourceElementById(sourceRoot, id) {
	if (!sourceRoot || !id) {
		return null;
	}

	const walker = document.createTreeWalker(sourceRoot, NodeFilter.SHOW_ELEMENT);
	let node = walker.nextNode();
	while (node) {
		if (node.getAttribute && node.getAttribute("id") === id) {
			return node;
		}
		node = walker.nextNode();
	}
	return null;
}

/**
 * Collects the descendant Text nodes of `root` in document order together
 * with their half-open offsets in the concatenated UTF-16 text.
 *
 * @param {Node} root
 * @returns {{units: Array<{node: Text, start: number, end: number}>, total: number}}
 */
function collectTextUnits(root) {
	const units = [];
	let offset = 0;

	const walker = document.createTreeWalker(root, NodeFilter.SHOW_TEXT);
	let textNode = walker.nextNode();
	while (textNode) {
		const length = textNode.data.length;
		units.push({ node: textNode, start: offset, end: offset + length });
		offset += length;
		textNode = walker.nextNode();
	}

	return { units, total: offset };
}

function isTextNode(node) {
	return node && node.nodeType === Node.TEXT_NODE;
}

/**
 * Builds the ordered inventory of rendered Text nodes for one completed
 * pagination run and answers forward/reverse location queries.
 */
export class SourceLocationMap {
	/**
	 * @param {Node} sourceRoot - `chunker.source` (parsed, annotated original).
	 * @param {HTMLElement} pagesArea - `chunker.pagesArea` holding `.pagedjs_page`.
	 * @param {Array<{element: HTMLElement, wrapper: HTMLElement, position: number}>} [pages]
	 *        - Chunker pages, in page order.
	 * @param {{hyphenGlyph?: string}} [options]
	 */
	constructor(sourceRoot, pagesArea, pages, options = {}) {
		this.sourceRoot = sourceRoot;
		this.pagesArea = pagesArea;
		this.hyphenGlyph = options.hyphenGlyph || DEFAULT_HYPHEN_GLYPH;

		/** @type {Map<string, Element>} source data-ref -> source element */
		this.sourceByRef = new Map();
		if (sourceRoot) {
			const refWalker = document.createTreeWalker(
				sourceRoot,
				NodeFilter.SHOW_ELEMENT,
			);
			let el = refWalker.nextNode();
			while (el) {
				const ref = el.getAttribute("data-ref");
				if (ref && !this.sourceByRef.has(ref)) {
					this.sourceByRef.set(ref, el);
				}
				el = refWalker.nextNode();
			}
		}

		/** @type {Map<Text, Segment>} rendered Text node -> its segment */
		this.segmentByNode = new WeakMap();
		/** @type {Segment[]} all rendered content text segments, document order */
		this.segments = [];
		/** @type {Map<Element, HeaderPresentation>} rendered THEAD -> classification */
		this.headerByThead = new WeakMap();

		this._buildHeaderIndex(pages);
		this._inventory(pages);
		this._alignSourceText();
	}

	/**
	 * Classifies every rendered THEAD copy by its source data-ref. The first
	 * presentation of a header is the original header; every later copy is a
	 * repeated table header.
	 *
	 * @param {Array} [pages]
	 * @private
	 */
	_buildHeaderIndex(pages) {
		const pageElements = this._pageElements(pages);
		/** @type {Map<string, Element[]>} */
		const theadsByRef = new Map();

		for (const pageEl of pageElements) {
			const theads = pageEl.querySelectorAll("thead");
			theads.forEach((thead) => {
				const ref = thead.getAttribute("data-ref");
				if (!ref) {
					return;
				}
				if (!theadsByRef.has(ref)) {
					theadsByRef.set(ref, []);
				}
				theadsByRef.get(ref).push(thead);
			});
		}

		for (const [ref, theads] of theadsByRef) {
			theads.forEach((thead, index) => {
				this.headerByThead.set(thead, {
					ref,
					index,
					repeated: index > 0,
				});
			});
		}
	}

	_pageElements(pages) {
		if (pages && pages.length) {
			return pages.map((page) => page.element || page).filter(Boolean);
		}
		if (this.pagesArea) {
			return Array.from(this.pagesArea.querySelectorAll(".pagedjs_page"));
		}
		return [];
	}

	_pageWrapper(page) {
		if (page && page.wrapper && page.wrapper.nodeType === 1) {
			return page.wrapper;
		}
		const pageEl = page && (page.element || page);
		if (!pageEl || !pageEl.querySelector) {
			return null;
		}
		const content = pageEl.querySelector(".pagedjs_page_content");
		return (
			(content && content.firstElementChild) ||
			pageEl.querySelector(".pagedjs_page_content > div")
		);
	}

	_pageNumber(pageEl, index) {
		const n = Number(pageEl && pageEl.dataset && pageEl.dataset.pageNumber);
		return Number.isInteger(n) && n > 0 ? n : index + 1;
	}

	/**
	 * Walks the flowed wrapper of every page and records a segment for each
	 * rendered Text node that can be structurally tied to a source Text node.
	 *
	 * @param {Array} [pages]
	 * @private
	 */
	_inventory(pages) {
		const pageEntries = (pages && pages.length
			? pages.map((page, index) => ({
					pageEl: page.element || page,
					wrapper: this._pageWrapper(page),
					pageNumber: this._pageNumber(page.element || page, index),
				}))
			: this._pageElements().map((pageEl, index) => ({
					pageEl,
					wrapper: this._pageWrapper(pageEl),
					pageNumber: this._pageNumber(pageEl, index),
				}))
		);

		for (const entry of pageEntries) {
			const { wrapper, pageNumber, pageEl } = entry;
			if (!wrapper) {
				continue;
			}

			const walker = document.createTreeWalker(wrapper, NodeFilter.SHOW_TEXT);
			let textNode = walker.nextNode();
			while (textNode) {
				const segment = this._makeSegment(textNode, pageNumber, pageEl);
				if (segment) {
					this.segments.push(segment);
					this.segmentByNode.set(textNode, segment);
				}
				textNode = walker.nextNode();
			}
		}
	}

	/**
	 * @param {Text} textNode
	 * @param {number} pageNumber
	 * @param {HTMLElement} pageEl
	 * @returns {Segment|null}
	 * @private
	 */
	_makeSegment(textNode, pageNumber, pageEl) {
		const parent = textNode.parentNode;
		if (!parent || parent.nodeType !== Node.ELEMENT_NODE) {
			return null;
		}

		const ref = parent.getAttribute("data-ref");
		const sourceParent = ref ? this.sourceByRef.get(ref) : null;
		if (!sourceParent) {
			return null;
		}

		// Ordinal of this Text node among the direct Text children of its
		// rendered parent clone. Split pieces rebuild shallow parent clones
		// and append their text as the first (and usually only) Text child,
		// so the ordinal identifies the matching source Text child.
		let textOrdinal = 0;
		for (const child of parent.childNodes) {
			if (child === textNode) {
				break;
			}
			if (isTextNode(child)) {
				textOrdinal += 1;
			}
		}

		const sourceTextChildren = Array.from(sourceParent.childNodes).filter(
			isTextNode,
		);
		const sourceText =
			sourceTextChildren[Math.min(textOrdinal, sourceTextChildren.length - 1)] ||
			null;
		if (!sourceText) {
			return null;
		}

		let thead = parent.closest ? parent.closest("thead") : null;
		// `closest` from a Text node is unavailable in some DOMs; parent is an
		// element here, and the walk above starts at the parent.
		if (!thead && pageEl && pageEl.querySelector) {
			let ancestor = parent;
			while (ancestor && ancestor !== pageEl) {
				if (ancestor.tagName === "THEAD") {
					thead = ancestor;
					break;
				}
				ancestor = ancestor.parentElement;
			}
		}

		let zone = "body";
		let headerRef = null;
		let headerPresentation = null;
		if (thead) {
			headerPresentation = this.headerByThead.get(thead) || null;
			if (headerPresentation) {
				headerRef = headerPresentation.ref;
				zone = headerPresentation.repeated ? "header-replica" : "header-initial";
			} else {
				// The THEAD exists but was not indexed (no ref); treat it as a
				// header copy conservatively only when it is not the first one
				// is unknown, so classify as initial to keep forward lookup safe.
				zone = "header-initial";
			}
		}

		const raw = textNode.data;
		let cleaned = raw;
		let hasTrailingHyphen = false;
		if (raw.length > 0 && raw.charAt(raw.length - 1) === this.hyphenGlyph) {
			cleaned = raw.slice(0, -1);
			hasTrailingHyphen = true;
		}

		return {
			node: textNode,
			page: pageNumber,
			zone,
			headerRef,
			thead,
			headerPresentation,
			sourceText,
			raw,
			cleaned,
			cleanLength: cleaned.length,
			hasTrailingHyphen,
			stStart: 0,
			stEnd: 0,
		};
	}

	/**
	 * Assigns each segment its interval inside its source Text node. Segments
	 * of the same source Text form one ordered stream per presentation
	 * (body flow, initial header, or a single repeated header copy); the
	 * cleaned piece lengths tile the source text in document order.
	 *
	 * @private
	 */
	_alignSourceText() {
		/** @type {Map<Text, Segment[]>} */
		const bySourceText = new Map();
		for (const segment of this.segments) {
			const key = segment.sourceText;
			if (!bySourceText.has(key)) {
				bySourceText.set(key, []);
			}
			bySourceText.get(key).push(segment);
		}

		for (const segments of bySourceText.values()) {
			// Group streams: body segments share one stream; each THEAD
			// presentation is its own stream (initial header and every replica
			// are independent copies of the same source header text).
			/** @type {Map<object, Segment[]>} */
			const streams = new Map();
			for (const segment of segments) {
				let streamKey;
				if (segment.zone === "body") {
					streamKey = "body";
				} else {
					streamKey = segment.thead || `header-${segment.headerRef}`;
				}
				if (!streams.has(streamKey)) {
					streams.set(streamKey, []);
				}
				streams.get(streamKey).push(segment);
			}

			for (const stream of streams.values()) {
				let cursor = 0;
				for (const segment of stream) {
					segment.stStart = cursor;
					segment.stEnd = cursor + segment.cleanLength;
					cursor = segment.stEnd;
				}
			}
		}
	}

	/**
	 * Returns the E-local coordinate table for a source scope element.
	 *
	 * @param {Element} scope
	 * @returns {{units: Array, total: number, baseByText: WeakMap<Text, number>}}
	 * @private
	 */
	_scopeCoordinates(scope) {
		const { units, total } = collectTextUnits(scope);
		const baseByText = new WeakMap();
		for (const unit of units) {
			baseByText.set(unit.node, unit.start);
		}
		return { units, total, baseByText };
	}

	/**
	 * All forward-presentable segments for a source scope: body fragments and
	 * the INITIAL header only. Repeated header copies are excluded.
	 *
	 * @param {Element} scope
	 * @returns {Array<{segment: Segment, eStart: number, eEnd: number, base: number}>}
	 * @private
	 */
	_forwardSegments(scope) {
		const { baseByText } = this._scopeCoordinates(scope);
		const out = [];

		for (const segment of this.segments) {
			if (segment.zone === "header-replica") {
				continue;
			}
			if (!scope.contains(segment.sourceText)) {
				continue;
			}
			const base = baseByText.get(segment.sourceText);
			if (base === undefined) {
				continue;
			}
			const eStart = base + segment.stStart;
			const eEnd = base + segment.stEnd;
			out.push({ segment, eStart, eEnd, base });
		}

		out.sort((a, b) => a.eStart - b.eStart || a.segment.page - b.segment.page);
		return out;
	}

	/**
	 * Forward source-offset -> current preview location.
	 *
	 * @param {string} id
	 * @param {number} offset UTF-16 offset inside `#id` concatenated text.
	 * @param {'after'|'before'} [bias] Seam bias (default `'after'`).
	 * @returns {{page: number, node: Text, offset: number}|null}
	 */
	locate(id, offset, bias = "after") {
		const scope = findSourceElementById(this.sourceRoot, id);
		if (!scope) {
			return null;
		}

		const { total } = collectTextUnits(scope);
		if (!Number.isInteger(offset) || offset < 0 || offset > total) {
			return null;
		}

		const candidates = this._forwardSegments(scope);
		if (!candidates.length) {
			return null;
		}

		const wantBefore = bias === "before";

		// Exact seam: boundary where one fragment ends and another begins.
		const startingHere = candidates.filter((c) => c.eStart === offset);
		const endingHere = candidates.filter((c) => c.eEnd === offset);

		if (wantBefore && endingHere.length) {
			// Choose the earlier fragment's source end (its last source
			// character position; before any breaker-inserted hyphen).
			const choice = endingHere[endingHere.length - 1];
			const localOffset = offset - choice.eStart;
			return {
				page: choice.segment.page,
				node: choice.segment.node,
				offset: Math.max(0, Math.min(localOffset, choice.segment.node.data.length)),
			};
		}

		if (startingHere.length) {
			// `after` at a seam (or the default): start of the later fragment.
			const choice = startingHere[0];
			return {
				page: choice.segment.page,
				node: choice.segment.node,
				offset: 0,
			};
		}

		// Interior position of a fragment.
		const inside =
			candidates.find((c) => offset > c.eStart && offset < c.eEnd) ||
			candidates.find((c) => offset >= c.eStart && offset <= c.eEnd);
		if (!inside) {
			return null;
		}

		const localOffset = offset - inside.eStart;
		return {
			page: inside.segment.page,
			node: inside.segment.node,
			offset: Math.max(0, Math.min(localOffset, inside.segment.node.data.length)),
		};
	}

	/**
	 * Reverse a rendered Text node position into source coordinates.
	 *
	 * @param {string} id Scope id; counting is relative to that element's
	 *        concatenated Text nodes (nested ids are included in the scope).
	 * @param {Text} textNode A Text node from the current paginated DOM.
	 * @param {number} offset Position inside `textNode`.
	 * @returns {{id: string, offset: number, repeated: boolean}|null}
	 */
	reverse(id, textNode, offset) {
		if (!isTextNode(textNode)) {
			return null;
		}
		if (!Number.isInteger(offset) || offset < 0 || offset > textNode.data.length) {
			return null;
		}
		// Nodes from a previous preview round have been detached/removed and
		// are not part of this run's inventory.
		if (this.pagesArea && !this.pagesArea.contains(textNode)) {
			return null;
		}
		const segment = this.segmentByNode.get(textNode);
		if (!segment) {
			return null;
		}

		const scope = findSourceElementById(this.sourceRoot, id);
		if (!scope) {
			return null;
		}
		if (!scope.contains(segment.sourceText)) {
			return null;
		}

		const { baseByText } = this._scopeCoordinates(scope);
		const base = baseByText.get(segment.sourceText);
		if (base === undefined) {
			return null;
		}

		// Only the source-covered prefix of the rendered node maps back; a
		// trailing breaker hyphen is not source text and clamps to the end.
		const sourceLocalInText =
			segment.stStart + Math.min(offset, segment.cleanLength);
		const sourceOffset = base + sourceLocalInText;

		return {
			id,
			offset: sourceOffset,
			repeated: segment.zone === "header-replica",
		};
	}

	/**
	 * Page (1-based) of the first forward presentation of an id in the
	 * current layout — the element's initial body presentation or the
	 * original table header. Used by target-counter() selection so references
	 * point at the same page as the forward location rules.
	 *
	 * @param {string} id
	 * @returns {number|null}
	 */
	firstPageForId(id) {
		const scope = findSourceElementById(this.sourceRoot, id);
		if (!scope) {
			return null;
		}
		const candidates = this._forwardSegments(scope);
		if (!candidates.length) {
			return null;
		}
		// Inventory order is page/document order; `_forwardSegments` sorts by
		// source coordinate which is monotonic with presentation order. The
		// first candidate is the initial presentation.
		return candidates[0].segment.page;
	}

	/**
	 * Builds a transient map for the layout currently in progress and
	 * resolves the initial presentation page of `id`. Returns null when the
	 * target has not been laid out yet (callers should retry on a later page
	 * hook).
	 *
	 * @param {object} chunker The Chunker instance (source/pagesArea/pages).
	 * @param {string} id
	 * @returns {number|null}
	 */
	static resolvePageForCurrentLayout(chunker, id) {
		if (!chunker || !chunker.source || !chunker.pagesArea) {
			return null;
		}
		const map = new SourceLocationMap(
			chunker.source,
			chunker.pagesArea,
			chunker.pages,
			{ hyphenGlyph: chunker.settings && chunker.settings.hyphenGlyph },
		);
		return map.firstPageForId(id);
	}
}

export default SourceLocationMap;
