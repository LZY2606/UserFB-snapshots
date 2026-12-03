import EventEmitter from "event-emitter";

import Hook from "../utils/hook.js";
import Chunker from "../chunker/chunker.js";
import Polisher from "../polisher/polisher.js";
import SourceLocationMap from "../utils/source-map.js";

import { initializeHandlers, registerHandlers } from "../utils/handlers.js";

/**
 * The main class responsible for preparing, chunking, styling, and rendering content into paginated previews.
 *
 * Emits events:
 * - `page`: when a page is rendered
 * - `rendering`: when rendering starts
 * - `rendered`: when rendering finishes
 * - `size`: when page size is set
 * - `atpages`: when @page rules are processed
 */
class Previewer {
	/**
	 * Create a new Previewer instance.
	 * @param {Object} [options] - Optional configuration settings for rendering.
	 */
	constructor(options) {
		this.settings = options || {};

		this.polisher = new Polisher(false);

		this.chunker = new Chunker(undefined, undefined, this.settings);

		this.hooks = {
			beforePreview: new Hook(this),
			afterPreview: new Hook(this),
		};

		this.size = {
			width: {
				value: 8.5,
				unit: "in",
			},
			height: {
				value: 11,
				unit: "in",
			},
			format: undefined,
			orientation: undefined,
		};

		this.chunker.on("page", (page) => {
			this.emit("page", page);
		});

		this.chunker.on("rendering", () => {
			this.emit("rendering", this.chunker);
		});
	}

	/**
	 * Removes all callbacks from every Hook in a hooks map. Used before each
	 * preview run so handler instances from earlier runs do not accumulate.
	 *
	 * @param {Object<string, Hook>} hooks
	 */
	clearHandlerHooks(hooks) {
		if (!hooks) {
			return;
		}
		for (const key of Object.keys(hooks)) {
			const hook = hooks[key];
			if (hook && typeof hook.clear === "function") {
				hook.clear();
			}
		}
	}

	/**
	 * Initializes handler modules (like footnotes, counters, etc.) and sets up relevant events.
	 * @returns {EventEmitter} - The handler system that manages internal processing hooks.
	 */
	initializeHandlers() {
		let handlers = initializeHandlers(this.chunker, this.polisher, this);

		handlers.on("size", (size) => {
			this.size = size;
			this.emit("size", size);
		});

		handlers.on("atpages", (pages) => {
			this.atpages = pages;
			this.emit("atpages", pages);
		});

		return handlers;
	}

	/**
	 * Registers handlers with custom logic or extensions.
	 * @returns {*} - The result of the registerHandlers function.
	 */
	registerHandlers() {
		return registerHandlers.apply(registerHandlers, arguments);
	}

	/**
	 * Retrieve a query parameter from the current URL.
	 * @param {string} name - Name of the parameter.
	 * @returns {string} - Value of the parameter if found.
	 */
	getParams(name) {
		let param;
		let url = new URL(window.location);
		let params = new URLSearchParams(url.search);
		for (var pair of params.entries()) {
			if (pair[0] === name) {
				param = pair[1];
			}
		}
		return param;
	}

	/**
	 * Wraps the contents of the `<body>` in a `<template>` element if not already present.
	 * This is used to preserve the original content for chunking and layout.
	 *
	 * @returns {DocumentFragment} - The wrapped content.
	 */
	wrapContent() {
		let body = document.querySelector("body");
		let template = body.querySelector(
			":scope > template[data-ref='pagedjs-content']",
		);

		if (!template) {
			template = document.createElement("template");
			template.dataset.ref = "pagedjs-content";
			template.innerHTML = body.innerHTML;
			body.innerHTML = "";
			body.appendChild(template);
		}

		return template.content;
	}

	/**
	 * Removes stylesheets and inline `<style>` elements that should not be processed.
	 * Also returns the list of removed styles for reprocessing later.
	 *
	 * @param {Document} [doc=document] - The document to process styles from.
	 * @returns {Array} - Array of stylesheet hrefs or inline style objects.
	 */
	removeStyles(doc = document) {
		const stylesheets = Array.from(
			doc.querySelectorAll(
				"link[rel='stylesheet']:not([data-pagedjs-ignore], [media~='screen'])",
			),
		);
		const inlineStyles = Array.from(
			doc.querySelectorAll(
				"style:not([data-pagedjs-inserted-styles], [data-pagedjs-ignore], [media~='screen'])",
			),
		);
		const elements = [...stylesheets, ...inlineStyles];

		return elements
			.sort((a, b) => {
				const position = a.compareDocumentPosition(b);
				if (position === Node.DOCUMENT_POSITION_PRECEDING) return 1;
				if (position === Node.DOCUMENT_POSITION_FOLLOWING) return -1;
				return 0;
			})
			.map((element) => {
				if (element.nodeName === "STYLE") {
					const obj = {};
					obj[window.location.href] = element.textContent;
					element.remove();
					return obj;
				}
				if (element.nodeName === "LINK") {
					element.remove();
					return element.href;
				}
				console.warn(`Unable to process: ${element}, ignoring.`);
			});
	}

	/**
	 * Main method for rendering content into paged preview.
	 * Triggers hooks and events, applies stylesheets, chunks the content, and returns the flow result.
	 *
	 * @param {HTMLElement|DocumentFragment|string} [content] - The content to render.
	 * @param {Array<string|Object>} [stylesheets] - List of stylesheet hrefs or inline styles to apply.
	 * @param {HTMLElement|string} [renderTo] - Element or selector where rendered content will be inserted.
	 * @returns {Promise<Object>} - Resolves to the rendered flow object with performance and size metadata.
	 */
	async preview(content, stylesheets, renderTo) {
		await this.hooks.beforePreview.trigger(content, renderTo);

		if (!content) {
			content = this.wrapContent();
		}

		if (!stylesheets) {
			stylesheets = this.removeStyles();
		}

		this.polisher.setup();

		// Handlers register onto the long-lived chunker/polisher Hook maps.
		// A Previewer may preview the same source again (e.g. after a paper
		// size or font change); drop the previous run's callbacks so each run
		// has exactly one set of handlers acting on its own parse/DOM.
		this.clearHandlerHooks(this.chunker.hooks);
		this.clearHandlerHooks(this.polisher.hooks);

		this.handlers = this.initializeHandlers();

		await this.polisher.add(...stylesheets);

		let startTime = performance.now();

		let flow = await this.chunker.flow(content, renderTo);

		let endTime = performance.now();

		flow.performance = endTime - startTime;
		flow.size = this.size;

		// Build the source <-> paginated-DOM correspondence for this run. It is
		// rebuilt on every preview so bookmarks saved against the original
		// content survive paper-size/font changes and old preview nodes are
		// rejected by sourcePosition().
		this.sourceMap = new SourceLocationMap(
			this.chunker.source,
			this.chunker.pagesArea,
			this.chunker.pages,
			{ hyphenGlyph: this.chunker.settings && this.chunker.settings.hyphenGlyph },
		);

		this.emit("rendered", flow);

		await this.hooks.afterPreview.trigger(flow.pages);

		return flow;
	}

	/**
	 * Maps a position in the original source element (UTF-16 offset over its
	 * concatenated Text nodes in document order) to the current preview DOM.
	 *
	 * Forward lookup only follows the body-flow presentation of the source:
	 * positions inside a table header resolve to the original (first) header,
	 * never to a repeated header copy on a later page. At a seam between two
	 * body fragments, `bias: "after"` (the default) selects the start of the
	 * later fragment and `bias: "before"` selects the end of the earlier one.
	 *
	 * This method is read-only: it never mutates the source content or adds
	 * source markers to the rendered DOM.
	 *
	 * @param {string} id - Unique id of an element in the original content.
	 * @param {number} offset - UTF-16 code-unit offset within the element's
	 *        concatenated descendant Text nodes (whitespace counted as-is).
	 * @param {'after'|'before'} [bias='after'] - Seam preference.
	 * @returns {{page: number, node: Text, offset: number}|null}
	 *          `page` is 1-based; `node` is the actual paginated Text node.
	 */
	locateSource(id, offset, bias = "after") {
		if (!this.sourceMap) {
			this.sourceMap = new SourceLocationMap(
				this.chunker.source,
				this.chunker.pagesArea,
				this.chunker.pages,
				{ hyphenGlyph: this.chunker.settings && this.chunker.settings.hyphenGlyph },
			);
		}
		return this.sourceMap.locate(id, offset, bias);
	}

	/**
	 * Reverse-maps a Text node position in the current paginated DOM back to
	 * the original source coordinates. Accepts text from body fragments as
	 * well as repeated table-header copies.
	 *
	 * The `id` scopes the source range: offsets are counted over that
	 * element's own concatenated Text nodes, so nested ids are counted
	 * relative to the passed scope.
	 *
	 * @param {string} id - Scope id of the original source element.
	 * @param {Text} textNode - Text node from the current paginated DOM.
	 * @param {number} offset - Position inside `textNode`.
	 * @returns {{id: string, offset: number, repeated: boolean}|null}
	 *          `repeated` is true when the node belongs to a repeated header.
	 */
	sourcePosition(id, textNode, offset) {
		if (!this.sourceMap) {
			this.sourceMap = new SourceLocationMap(
				this.chunker.source,
				this.chunker.pagesArea,
				this.chunker.pages,
				{ hyphenGlyph: this.chunker.settings && this.chunker.settings.hyphenGlyph },
			);
		}
		return this.sourceMap.reverse(id, textNode, offset);
	}
}

// Add event emitter behavior to the Previewer prototype
EventEmitter(Previewer.prototype);

export default Previewer;
