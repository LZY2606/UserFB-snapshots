/**
 * Automated checks for source-position navigation in the Paged.js Previewer.
 *
 * Run with:  node task_support/target.mjs
 * (CHROME_BIN may point at a local Chromium/Chrome executable; see browser.mjs.)
 *
 * The four exported groups are driven by groups.mjs, which supplies an
 * assertion proxy (`assert`) and the shared Playwright `browser`. Every group
 * drives the REAL bundled src through real Chrome pagination and inspects the
 * actual `.pagedjs_page` DOM; seam expectations are derived from an
 * independent structural enumeration of the rendered fragments, never from
 * the SourceLocationMap under test.
 */

import { runtime } from "./browser.mjs";

const BUNDLE = await runtime();

/* ------------------------------------------------------------------ */
/* Fixture builders                                                    */
/* ------------------------------------------------------------------ */

const WORDS = [
	"alpha", "bravo", "charlie", "delta", "echo",
	"foxtrot", "golf", "hotel", "india", "juliet",
];

// Long paragraph of unique numbered tokens separated by spaces, optionally
// with a surrogate-pair emoji (UTF-16 code-unit counting).
function buildParaText(tokenCount = 220, emojiAtToken = 100) {
	const tokens = [];
	for (let i = 0; i < tokenCount; i++) {
		if (i === emojiAtToken) {
			tokens.push("😀");
		}
		tokens.push(`w${String(i).padStart(4, "0")}`);
	}
	return tokens.join(" ");
}

const PARA_TEXT = buildParaText();
const NESTED_INNER_TEXT = buildParaText(60, -1);
const OUTER_PREFIX = "Outer prefix ";

const PAGINATION_HTML = `<article>
<p id="para">${PARA_TEXT}</p>
<p id="after-para">Paragraph after the long one, marker tail.</p>
<p id="outer">${OUTER_PREFIX}<span id="inner">${NESTED_INNER_TEXT}</span> outer suffix</p>
</article>`;

const PAGINATION_CSS = `
@page { size: 190px 260px; margin: 12px; }
body { margin: 0; font: 13px/1.45 Arial, "Helvetica Neue", sans-serif; color: #111; }
p { margin: 0 0 6px; }
span { font-style: italic; }
`;

function buildTableHtml({ rows = 46, identicalRow = 20, heading = "Chapter Header" } = {}) {
	const bodyRows = Array.from({ length: rows }, (_, i) => {
		const cell = i === identicalRow
			? `<td id="same-string">${heading}</td>`
			: `<td id="cell${i}">Row ${i} ${WORDS[i % WORDS.length]} ${WORDS[(i + 3) % WORDS.length]} text</td>`;
		return `<tr>${cell}</tr>`;
	}).join("");
	return `<article>
<p id="table-intro">Table replication fixture with enough rows to cross several pages. ${WORDS.repeat(2).slice(0, 120)}</p>
<table id="table">
<thead><tr><th id="heading">${heading}</th></tr></thead>
<tbody>${bodyRows}</tbody>
</table>
<p id="table-tail">After the table marker.</p>
</article>`;
}

// pagedjs rebuilds continuation THEAD copies with inline collapse styles;
// override them so the copies are real, visible header presentations.
const HEADER_VISIBLE_CSS = `
.pagedjs_page thead, .pagedjs_page thead tr, .pagedjs_page thead th {
	visibility: visible !important;
	opacity: 1 !important;
	line-height: normal !important;
	margin: 0 !important;
}
.pagedjs_page thead th {
	padding: 3px 4px !important;
	border: 1px solid #777 !important;
	background: #e9e9e9 !important;
	font-size: 12px !important;
}
`;

const REPLICAS_CSS = `
@page { size: 200px 280px; margin: 12px; }
body { margin: 0; font: 12px/1.35 Arial, sans-serif; }
table { width: 100%; border-collapse: collapse; }
th, td { border: 1px solid #999; padding: 2px 3px; vertical-align: top; }
${HEADER_VISIBLE_CSS}
`;

const REFLOW_HTML = `<article>
<p id="reflow-para">${PARA_TEXT}</p>
<p id="reflow-tail">Reflow tail marker.</p>
</article>`;

const REFLOW_CSS_A = `
@page { size: 160px 220px; margin: 10px; }
body { margin: 0; font: 12px/1.35 Arial, sans-serif; }
p { margin: 0 0 4px; }
`;

const REFLOW_CSS_B = `
@page { size: 380px 520px; margin: 24px; }
body { margin: 0; font: 17px/1.5 Arial, sans-serif; }
p { margin: 0 0 10px; }
`;

const REFERENCES_HTML = `<article>
<nav class="toc">
	<a class="ref" href="#end-target">End target</a>
	<a class="ref" href="#heading">Heading target</a>
	<a class="ref" href="#mid-cell">Mid cell target</a>
</nav>
<p id="lead">${Array.from({ length: 30 }, (_, i) => `Lead paragraph line ${i} ${WORDS[i % 10]} `).join("")}</p>
<table id="ref-table">
<thead><tr><th id="heading">Report Heading</th></tr></thead>
<tbody>
${Array.from({ length: 42 }, (_, i) => `<tr><td id="cell${i}">Row ${i} ${WORDS[i % 10]} detail text</td></tr>`).join("")}
<tr><td id="mid-cell">Mid cell with the target id</td></tr>
</tbody>
</table>
<p id="end-target">The final target paragraph at the end of the document, used by target-counter.</p>
</article>`;

const REFERENCES_CSS = `
@page { size: 200px 280px; margin: 14px; }
body { margin: 0; font: 13px/1.4 Arial, sans-serif; }
.toc a { display: block; margin: 2px 0; }
.ref::after { content: target-counter(attr(href), page); font-weight: bold; }
table { width: 100%; border-collapse: collapse; }
th, td { border: 1px solid #888; padding: 2px 3px; font-size: 11px; }
${HEADER_VISIBLE_CSS}
`;

const INCREMENT_HTML = `<article>
<a class="ref" href="#inc-target">Increment target</a>
<p id="inc-target">${Array.from({ length: 160 }, (_, i) => `Inc word ${i} ${WORDS[i % 10]} `).join("")}</p>
</article>`;

const INCREMENT_CSS = `
@page { size: 150px 210px; margin: 10px; }
body { margin: 0; font: 12px/1.3 Arial, sans-serif; counter-increment: page 2; }
.ref::after { content: target-counter(attr(href), page); }
`;

/* ------------------------------------------------------------------ */
/* Playwright helpers                                                  */
/* ------------------------------------------------------------------ */

async function newPreviewPage(browser) {
	const page = await browser.newPage({ viewport: { width: 1400, height: 1000 } });
	await page.setContent(
		'<!doctype html><html><head><meta charset="utf-8"></head>' +
			'<body style="margin:0"><div id="mount"></div></body></html>',
	);
	await page.addScriptTag({ content: BUNDLE });
	return page;
}

/* ------------------------------------------------------------------ */
/* Group 1: pagination — real splits, seam bias, offsets, nested scope  */
/* ------------------------------------------------------------------ */

export async function pagination({ assert, browser }) {
	const page = await newPreviewPage(browser);
	try {
		const report = await page.evaluate(async (cfg) => {
			const { html, css } = cfg;
			const mount = document.getElementById("mount");
			const p = new Paged.Previewer();
			const flow = await p.preview(html, [{ "http://local/print.css": css }], mount);
			await new Promise((r) => setTimeout(r, 300));

			const pages = Array.from(mount.querySelectorAll(".pagedjs_page"));
			const pageNumberOf = (node) =>
				Number(node.closest(".pagedjs_page").dataset.pageNumber);

			const refRoot = document.createRange().createContextualFragment(html);
			const refPara = refRoot.querySelector("#para");
			const paraSourceText = refPara.textContent;
			const emojiOffset = paraSourceText.indexOf("😀");

			const sourceBefore = p.chunker.source.querySelector("#para").textContent;

			// Independent oracle: rendered clones of #para in document order.
			const paraClones = Array.from(mount.querySelectorAll('[data-id="para"]'));
			const fragments = paraClones.map((pe) => {
				const tn = Array.from(pe.childNodes).find((n) => n.nodeType === 3);
				const raw = tn.data;
				const sourceLen = raw.endsWith("‑") ? raw.length - 1 : raw.length;
				return { page: pageNumberOf(pe), node: tn, rawLen: raw.length, sourceLen };
			});

			const checks = [];
			const check = (name, ok, detail = null) =>
				checks.push({ name, ok: !!ok, detail });

			check("Previewer exposes locateSource", typeof p.locateSource === "function");
			check("Previewer exposes sourcePosition", typeof p.sourcePosition === "function");
			check("DOM page count equals flow total", pages.length === flow.total, {
				dom: pages.length, flow: flow.total,
			});
			check("at least three pages rendered", pages.length >= 3, pages.length);
			check("every page has a 1-based data-page-number",
				pages.every((pg, i) => Number(pg.dataset.pageNumber) === i + 1));
			check("long paragraph really split into >=2 body fragments",
				fragments.length >= 2, fragments.length);
			check("fragment pages are non-decreasing",
				fragments.every((f, i) => i === 0 || f.page >= fragments[i - 1].page));

			const seam = fragments[0].sourceLen;

			const afterSeam = p.locateSource("para", seam, "after");
			check("seam after -> exact later fragment Text node at offset 0",
				afterSeam &&
					afterSeam.node.nodeType === 3 &&
					afterSeam.node === fragments[1].node &&
					afterSeam.offset === 0 &&
					afterSeam.page === fragments[1].page,
				afterSeam && { page: afterSeam.page, offset: afterSeam.offset });

			const beforeSeam = p.locateSource("para", seam, "before");
			check("seam before -> exact earlier fragment at its source end",
				beforeSeam &&
					beforeSeam.node.nodeType === 3 &&
					beforeSeam.node === fragments[0].node &&
					beforeSeam.offset === fragments[0].sourceLen &&
					beforeSeam.page === fragments[0].page,
				beforeSeam && { page: beforeSeam.page, offset: beforeSeam.offset });

			const defaultSeam = p.locateSource("para", seam);
			check("default bias is after",
				defaultSeam && defaultSeam.node === fragments[1].node && defaultSeam.offset === 0);

			const offsets = [
				0, 1, 42, Math.floor(paraSourceText.length / 2),
				emojiOffset, emojiOffset + 1, paraSourceText.length - 1, paraSourceText.length,
			].filter((o, i, arr) => Number.isInteger(o) && o >= 0 && arr.indexOf(o) === i);

			const roundTrips = [];
			for (const off of offsets) {
				const loc = p.locateSource("para", off, "after");
				const rev = loc ? p.sourcePosition("para", loc.node, loc.offset) : null;
				const ok =
					!!loc && loc.node.nodeType === 3 && loc.page >= 1 &&
					loc.offset >= 0 && loc.offset <= loc.node.data.length &&
					!!rev && rev.id === "para" && rev.offset === off && rev.repeated === false;
				roundTrips.push({ off, ok, got: rev ? rev.offset : null, page: loc ? loc.page : null });
				check(`round-trip offset ${off}`, ok, { got: rev && rev.offset });
			}

			const revInterior = p.sourcePosition("para", fragments[1].node, 3);
			check("reverse into later fragment adds fragment base",
				revInterior && revInterior.id === "para" &&
					revInterior.offset === seam + 3 && revInterior.repeated === false,
				revInterior);

			const sourceAfter = p.chunker.source.querySelector("#para").textContent;
			check("source paragraph text unchanged by queries",
				sourceBefore === sourceAfter && sourceAfter === paraSourceText);
			check("no source-marker attributes introduced",
				!p.chunker.source.querySelector("#para").hasAttribute("data-source-location"));

			check("unknown id -> null", p.locateSource("no-such-id", 0) === null);
			check("offset beyond length -> null",
				p.locateSource("para", paraSourceText.length + 5) === null);
			check("negative offset -> null", p.locateSource("para", -2) === null);
			check("reverse with element node -> null",
				p.sourcePosition("para", fragments[0].node.parentElement, 0) === null);
			check("reverse with detached text -> null",
				p.sourcePosition("para", document.createTextNode("orphan"), 0) === null);

			// Nested id scope counting.
			const innerSpan = mount.querySelector('[data-id="inner"]');
			const innerText = innerSpan && Array.from(innerSpan.childNodes).find((n) => n.nodeType === 3);
			check("nested #inner rendered text found", !!innerText);
			if (innerText) {
				const revOuter0 = p.sourcePosition("outer", innerText, 0);
				check("outer scope counts preceding text (inner starts at 13)",
					revOuter0 && revOuter0.id === "outer" && revOuter0.offset === cfg.outerPrefixLength,
					revOuter0);
				const revInner10 = p.sourcePosition("inner", innerText, 10);
				check("inner scope counts from its own text start",
					revInner10 && revInner10.id === "inner" && revInner10.offset === 10,
					revInner10);
				const locInner10 = p.locateSource("inner", 10);
				check("locateSource(inner,10) returns the nested Text node",
					locInner10 && locInner10.node === innerText && locInner10.offset === 10 &&
						locInner10.page === pageNumberOf(innerSpan),
					locInner10 && { page: locInner10.page, offset: locInner10.offset });
				const locOuter = p.locateSource("outer", cfg.outerPrefixLength + 10);
				check("outer offset into nested span maps to same node/offset",
					locOuter && locOuter.node === innerText && locOuter.offset === 10,
					locOuter && { offset: locOuter.offset });
			}

			const failedPagination = checks.filter((c) => !c.ok);
			if (failedPagination.length) {
				throw new Error("pagination in-page checks failed: " + JSON.stringify(failedPagination, null, 1));
			}

			return {
				pageCount: pages.length,
				flowTotal: flow.total,
				fragmentCount: fragments.length,
				seam,
				emojiOffset,
				paraLength: paraSourceText.length,
				roundTrips,
				checkCount: checks.length,
				seamAfterPage: afterSeam.page,
				seamBeforePage: beforeSeam.page,
				nestedChecked: !!innerText,
			};
		},
		{ html: PAGINATION_HTML, css: PAGINATION_CSS, outerPrefixLength: OUTER_PREFIX.length },
	);

		assert.equal(typeof report.checkCount, "number");
		assert.ok(report.checkCount >= 20, `pagination ran ${report.checkCount} in-page checks`);
		assert.ok(report.pageCount >= 3, "pagination: at least 3 actual pages");
		assert.equal(report.pageCount, report.flowTotal, "pagination: DOM pages match flow total");
		assert.ok(report.fragmentCount >= 2, "pagination: paragraph really split");
		assert.ok(report.seamAfterPage !== report.seamBeforePage || report.fragmentCount > 2,
			"pagination: seam fragments live on distinct pages where possible");
		assert.ok(report.roundTrips.length >= 6, "pagination: multiple offset round-trips");
		for (const rt of report.roundTrips) {
			assert.ok(rt.ok, `pagination round-trip at offset ${rt.off} (got ${rt.got})`);
		}
		assert.ok(report.emojiOffset >= 0, "pagination: emoji offset located");
		assert.ok(report.nestedChecked, "pagination: nested id fixture present");
	} finally {
		await page.close();
	}
}

/* ------------------------------------------------------------------ */
/* Group 2: replicas — repeated table headers + identical strings       */
/* ------------------------------------------------------------------ */

export async function replicas({ assert, browser }) {
	const page = await newPreviewPage(browser);
	try {
		const html = buildTableHtml();
		const report = await page.evaluate(async (cfg) => {
			const { html, css } = cfg;
			const mount = document.getElementById("mount");
			const p = new Paged.Previewer();
			const flow = await p.preview(html, [{ "http://local/print.css": css }], mount);
			await new Promise((r) => setTimeout(r, 350));

			const pages = Array.from(mount.querySelectorAll(".pagedjs_page"));
			const pageNumberOf = (node) =>
				Number(node.closest(".pagedjs_page").dataset.pageNumber);

			const theads = Array.from(mount.querySelectorAll("thead"));
			const headerTextOf = (thead) => {
				const th = thead.querySelector("th");
				return th ? Array.from(th.childNodes).find((n) => n.nodeType === 3) : null;
			};
			const initialThead = theads[0];
			const initialHeaderText = initialThead ? headerTextOf(initialThead) : null;
			const replicaTheads = theads.slice(1);
			const replicaHeaderTexts = replicaTheads.map(headerTextOf).filter(Boolean);

			// Reference table offset of the identical-string body cell.
			const refRoot = document.createRange().createContextualFragment(html);
			const refTable = refRoot.querySelector("#table");
			const sameRefCell = refRoot.querySelector("#same-string");
			let sameTableOffset = -1;
			if (sameRefCell) {
				let cursor = 0;
				const walker = document.createTreeWalker(refTable, NodeFilter.SHOW_TEXT);
				let t = walker.nextNode();
				while (t) {
					if (sameRefCell.contains(t)) {
						sameTableOffset = cursor;
						break;
					}
					cursor += t.data.length;
					t = walker.nextNode();
				}
			}

			const sameCellRendered = mount.querySelector('[data-id="same-string"]');
			const sameCellText = sameCellRendered
				? Array.from(sameCellRendered.childNodes).find((n) => n.nodeType === 3)
				: null;

			const checks = [];
			const check = (name, ok, detail = null) =>
				checks.push({ name, ok: !!ok, detail });

			check("table produced at least two THEAD presentations", theads.length >= 2, theads.length);
			check("at least one repeated header copy", replicaTheads.length >= 1, replicaTheads.length);
			check("all THEAD copies share the source data-ref",
				theads.every((th) => th.getAttribute("data-ref") === initialThead.getAttribute("data-ref")));
			check("initial header Text node found", !!initialHeaderText);
			check("replica header Text nodes found", replicaHeaderTexts.length === replicaTheads.length);

			// Forward lookup must stay on the INITIAL header.
			const locStart = p.locateSource("heading", 0);
			check("locateSource(heading,0) is the initial header node",
				locStart && locStart.node === initialHeaderText &&
					locStart.page === pageNumberOf(initialThead),
				locStart && { page: locStart.page });
			const locMid = p.locateSource("heading", 7);
			check("locateSource(heading,7) stays on the initial header",
				locMid && locMid.node === initialHeaderText && locMid.offset === 7,
				locMid && { offset: locMid.offset });
			check("initial header page precedes every replica page",
				replicaTheads.every((th) => pageNumberOf(th) > pageNumberOf(initialThead)),
				[pageNumberOf(initialThead), ...replicaTheads.map(pageNumberOf)]);

			// Reverse lookup on the initial header: not repeated.
			const revInitial = p.sourcePosition("heading", initialHeaderText, 5);
			check("initial header reverse -> repeated=false at offset 5",
				revInitial && revInitial.id === "heading" &&
					revInitial.offset === 5 && revInitial.repeated === false,
				revInitial);

			// Every replica reverse-maps with repeated=true.
			const replicaResults = [];
			for (const rt of replicaHeaderTexts) {
				const rev = p.sourcePosition("heading", rt, 4);
				replicaResults.push(rev);
				check("replica header reverse -> repeated=true offset 4",
					rev && rev.id === "heading" && rev.offset === 4 && rev.repeated === true, rev);
			}

			// Table scope on a replica header reports the header's table offset.
			const revTableReplica = p.sourcePosition("table", replicaHeaderTexts[0], 0);
			check("table-scope reverse of replica header -> offset 0 repeated",
				revTableReplica && revTableReplica.id === "table" &&
					revTableReplica.offset === 0 && revTableReplica.repeated === true,
				revTableReplica);

			// The body cell with the EXACT same string as the header must map to
			// its own structural offset, never to the header's first match.
			check("identical-string body cell rendered", !!sameCellText, { sameTableOffset });
			if (sameCellText) {
				const revSameTable = p.sourcePosition("table", sameCellText, 0);
				check("identical body string maps to its structural table offset",
					revSameTable && revSameTable.id === "table" &&
						revSameTable.offset === sameTableOffset &&
						revSameTable.offset > 0 && revSameTable.repeated === false,
					{ got: revSameTable, expected: sameTableOffset });
				const revSameOwn = p.sourcePosition("same-string", sameCellText, 0);
				check("same-string cell own scope -> offset 0",
					revSameOwn && revSameOwn.id === "same-string" &&
						revSameOwn.offset === 0 && revSameOwn.repeated === false,
					revSameOwn);
				// And the header lookup never lands on the body cell node.
				check("heading locate node differs from identical body cell",
					p.locateSource("heading", 0).node !== sameCellText);
			}

			// A replica node from a removed round is still rejected by the API
			// when it is not in the current map (sanity: unknown node).
			check("reverse of detached header text -> null",
				p.sourcePosition("heading", doc.createTextNode("Chapter Header"), 0) === null);

			const failedReplicas = checks.filter((c) => !c.ok);
			if (failedReplicas.length) {
				throw new Error("replicas in-page checks failed: " + JSON.stringify(failedReplicas, null, 1));
			}

			return {
				pageCount: pages.length,
				flowTotal: flow.total,
				theadCount: theads.length,
				replicaCount: replicaTheads.length,
				initialHeaderPage: pageNumberOf(initialThead),
				replicaPages: replicaTheads.map(pageNumberOf),
				replicaAllRepeated: replicaResults.every((r) => r && r.repeated === true),
				revInitial,
				sameTableOffset,
				checkCount: checks.length,
			};
		},
		{ html, css: REPLICAS_CSS },
	);

		assert.equal(report.pageCount, report.flowTotal, "replicas: page count matches flow");
		assert.ok(report.pageCount >= 3, "replicas: table spans multiple pages");
		assert.ok(report.theadCount >= 2, `replicas: >=2 THEAD copies (got ${report.theadCount})`);
		assert.ok(report.replicaCount >= 1, "replicas: at least one repeated header");
		assert.ok(report.replicaAllRepeated, "replicas: every copy reports repeated=true");
		assert.equal(report.revInitial && report.revInitial.repeated, false,
			"replicas: initial header reports repeated=false");
		assert.ok(report.replicaPages.every((pg) => pg > report.initialHeaderPage),
			"replicas: copies are on later pages than the initial header");
		assert.ok(report.sameTableOffset > 0, "replicas: identical body cell has a distinct table offset");
		assert.ok(report.checkCount >= 10, `replicas: ran ${report.checkCount} in-page checks`);
	} finally {
		await page.close();
	}
}

/* ------------------------------------------------------------------ */
/* Group 3: reflow — saved bookmarks survive size/font changes        */
/* ------------------------------------------------------------------ */

export async function reflow({ assert, browser }) {
	const page = await newPreviewPage(browser);
	try {
		const bookmarkOffset = Math.floor(PARA_TEXT.length / 2);
		const report = await page.evaluate(async (cfg) => {
			const { html, cssA, cssB, bookmarkOffset } = cfg;
			const mount = document.getElementById("mount");
			const p = new Paged.Previewer();

			await p.preview(html, [{ "http://local/print.css": cssA }], mount);
			await new Promise((r) => setTimeout(r, 300));

			const pageNumberOf = (node) =>
				Number(node.closest(".pagedjs_page").dataset.pageNumber);

			const oracleFragments = () =>
				Array.from(mount.querySelectorAll('[data-id="reflow-para"]')).map((pe) => {
					const tn = Array.from(pe.childNodes).find((n) => n.nodeType === 3);
					const raw = tn.data;
					return { page: pageNumberOf(pe), node: tn, sourceLen: raw.endsWith("‑") ? raw.length - 1 : raw.length };
				});

			const fragmentsA = oracleFragments();
			const seamA = fragmentsA[0].sourceLen;
			const seamAAfter = p.locateSource("reflow-para", seamA, "after");
			const seamABefore = p.locateSource("reflow-para", seamA, "before");
			const bookmark = { id: "reflow-para", offset: bookmarkOffset, bias: "after" };
			const locA = p.locateSource(bookmark.id, bookmark.offset, bookmark.bias);
			const bookmarkJson = JSON.parse(JSON.stringify(bookmark));

			const checks = [];
			const check = (name, ok, detail = null) =>
				checks.push({ name, ok: !!ok, detail });

			check("size A splits the paragraph", fragmentsA.length >= 2, fragmentsA.length);
			check("size A bookmark resolves", !!locA && locA.node.nodeType === 3, locA);
			check("size A seam after/before are distinct nodes",
				seamAAfter && seamABefore && seamAAfter.node !== seamABefore.node);
			const rtA = p.sourcePosition(bookmark.id, locA.node, locA.offset);
			check("size A bookmark round-trips", rtA && rtA.offset === bookmarkOffset, rtA);

			const oldNode = locA.node;
			const oldOffset = locA.offset;
			const oldSeamAfterNode = seamAAfter.node;

			// Re-preview the SAME source on the SAME Previewer with a different
			// paper size and font size (the saved bookmark is untouched).
			await p.preview(html, [{ "http://local/print.css": cssB }], mount);
			await new Promise((r) => setTimeout(r, 350));

			const pagesB = Array.from(mount.querySelectorAll(".pagedjs_page"));
			const fragmentsB = oracleFragments();
			const seamB = fragmentsB[0].sourceLen;
			const seamBAfter = p.locateSource("reflow-para", seamB, "after");
			const seamBBefore = p.locateSource("reflow-para", seamB, "before");

			const restored = p.locateSource(bookmarkJson.id, bookmarkJson.offset, bookmarkJson.bias);
			const rtB = restored ? p.sourcePosition(bookmarkJson.id, restored.node, restored.offset) : null;

			check("size B produced pages", pagesB.length >= 1, pagesB.length);
			check("size B re-split the paragraph", fragmentsB.length >= 2, fragmentsB.length);
			check("saved bookmark restores after reflow",
				!!restored && restored.node.nodeType === 3 &&
					restored.page >= 1 && restored.offset >= 0 &&
					restored.offset <= restored.node.data.length,
				restored && { page: restored.page, offset: restored.offset });
			check("restored bookmark round-trips to the same source offset",
				rtB && rtB.id === bookmark.id && rtB.offset === bookmarkOffset && rtB.repeated === false,
				rtB);
			check("reflow changed page or node position",
				restored.page !== locA.page || restored.node !== oldNode || restored.offset !== oldOffset,
				{ pageA: locA.page, pageB: restored.page, offsetA: oldOffset, offsetB: restored.offset });
			check("new seam after points at later fragment",
				seamBAfter && seamBAfter.node === fragmentsB[1].node && seamBAfter.offset === 0);
			check("new seam before points at earlier fragment end",
				seamBBefore && seamBBefore.node === fragmentsB[0].node &&
					seamBBefore.offset === fragmentsB[0].sourceLen);

			// Nodes from the removed round must reverse to null.
			const staleBookmark = p.sourcePosition("reflow-para", oldNode, oldOffset);
			check("old-round bookmark node -> null after re-preview", staleBookmark === null, staleBookmark);
			const staleSeam = p.sourcePosition("reflow-para", oldSeamAfterNode, 0);
			check("old-round seam node -> null after re-preview", staleSeam === null, staleSeam);
			check("old nodes are detached", !oldNode.isConnected && !oldSeamAfterNode.isConnected);
			// Current map still works.
			check("current-round node resolves", !!rtB && rtB.offset === bookmarkOffset);

			const failedReflow = checks.filter((c) => !c.ok);
			if (failedReflow.length) {
				throw new Error("reflow in-page checks failed: " + JSON.stringify(failedReflow, null, 1));
			}

			return {
				pagesB: pagesB.length,
				fragmentsA: fragmentsA.length,
				fragmentsB: fragmentsB.length,
				bookmark,
				bookmarkJson,
				pageA: locA.page,
				offsetA: oldOffset,
				pageB: restored.page,
				offsetB: restored.offset,
				roundTripB: rtB,
				staleBookmark,
				staleSeam,
				checkCount: checks.length,
				seamChanged: seamA !== seamB,
			};
		},
		{ html: REFLOW_HTML, cssA: REFLOW_CSS_A, cssB: REFLOW_CSS_B, bookmarkOffset },
	);

		assert.deepEqual(report.bookmarkJson, report.bookmark, "reflow: bookmark is JSON-serializable");
		assert.equal(report.bookmark.id, "reflow-para");
		assert.equal(report.bookmark.offset, bookmarkOffset);
		assert.equal(report.bookmark.bias, "after");
		assert.ok(report.fragmentsA >= 2 && report.fragmentsB >= 2, "reflow: both layouts really split");
		assert.ok(report.pagesB >= 1, "reflow: new layout has pages");
		assert.ok(report.pageB >= 1, "reflow: restored page is 1-based");
		assert.ok(report.roundTripB && report.roundTripB.offset === bookmarkOffset,
			"reflow: restored bookmark returns to saved source offset");
		assert.equal(report.staleBookmark, null, "reflow: old bookmark node rejected");
		assert.equal(report.staleSeam, null, "reflow: old seam node rejected");
		assert.ok(report.checkCount >= 12, `reflow: ran ${report.checkCount} in-page checks`);
	} finally {
		await page.close();
	}
}

/* ------------------------------------------------------------------ */
/* Group 4: references — target-counter(attr(href), page) uses same    */
/* body-source page rules and keeps reset/increment arithmetic         */
/* ------------------------------------------------------------------ */

export async function references({ assert, browser }) {
	const page = await newPreviewPage(browser);
	try {
		const report = await page.evaluate(async (cfg) => {
			const { html, css, incHtml, incCss } = cfg;
			const mount = document.getElementById("mount");
			const p = new Paged.Previewer();
			await p.preview(html, [{ "http://local/print.css": css }], mount);
			await new Promise((r) => setTimeout(r, 400));

			const pages = Array.from(mount.querySelectorAll(".pagedjs_page"));
			const pageNumberOf = (node) =>
				Number(node.closest(".pagedjs_page").dataset.pageNumber);
			const firstDataIdPage = (id) => {
				const el = mount.querySelector(`[data-id="${id}"]`);
				return el ? pageNumberOf(el) : null;
			};

			const theads = Array.from(mount.querySelectorAll("thead"));
			const initialHeadingPage = theads[0] ? pageNumberOf(theads[0]) : null;
			const replicaHeadingPages = theads.slice(1).map(pageNumberOf);

			const expected = {
				"#end-target": firstDataIdPage("end-target"),
				"#heading": initialHeadingPage,
				"#mid-cell": firstDataIdPage("mid-cell"),
			};

			const pseudoCounter = (refEl) => {
				const raw = window.getComputedStyle(refEl, "::after").content;
				const digits = String(raw).replace(/[^0-9]/g, "");
				return digits === "" ? null : Number(digits);
			};

			const refs = Array.from(mount.querySelectorAll(".ref")).map((a) => {
				const href = a.getAttribute("href");
				const markedAttr = Array.from(a.attributes)
					.map((at) => at.name)
					.find((name) => name.startsWith("data-target-counter-"));
				let rulePage = null;
				let ruleVar = null;
				if (markedAttr) {
					const uuid = a.getAttribute(markedAttr);
					ruleVar = markedAttr.replace(/^data-/, "");
					for (const sheet of Array.from(document.styleSheets)) {
						let rules;
						try { rules = sheet.cssRules; } catch { continue; }
						for (const rule of Array.from(rules)) {
							if (rule.selectorText && rule.selectorText.includes(uuid) &&
								/counter-reset:\s*target-counter-/.test(rule.cssText)) {
								const m = rule.cssText.match(/counter-reset:\s*(target-counter-[^\s]+)\s+(\d+)/);
								if (m) { ruleVar = m[1]; rulePage = Number(m[2]); }
							}
						}
					}
				}
				return {
					href,
					expectedPage: expected[href],
					pseudoPage: pseudoCounter(a),
					rulePage,
					marked: !!markedAttr,
				};
			});

			const checks = [];
			const check = (name, ok, detail = null) =>
				checks.push({ name, ok: !!ok, detail });

			check("table spans multiple pages with header copies",
				theads.length >= 2 && replicaHeadingPages.length >= 1,
				{ theads: theads.length, replicaHeadingPages });
			check("initial heading page precedes replica pages",
				initialHeadingPage != null &&
					replicaHeadingPages.every((pg) => pg > initialHeadingPage),
				{ initialHeadingPage, replicaHeadingPages });

			for (const r of refs) {
				check(`ref ${r.href} was marked by TargetCounters`, r.marked, r);
				check(`ref ${r.href} resolved a target page`, r.expectedPage != null, r);
				check(`ref ${r.href} inserted counter-reset rule at source-rule page`,
					r.rulePage === r.expectedPage, r);
				check(`ref ${r.href} ::after shows the target page`,
					r.pseudoPage === r.expectedPage, r);
			}

			// The heading reference must point at the INITIAL header page, not a
			// later repeated header copy.
			const headingRef = refs.find((r) => r.href === "#heading");
			check("heading reference uses initial header page (not replicas)",
				headingRef && headingRef.rulePage === initialHeadingPage &&
					headingRef.pseudoPage === initialHeadingPage &&
					!replicaHeadingPages.includes(headingRef.rulePage),
				headingRef);

			// ---- Existing page counter reset/increment arithmetic: increment 2 ----
			const mount2 = document.createElement("div");
			document.body.appendChild(mount2);
			const p2 = new Paged.Previewer();
			await p2.preview(incHtml, [{ "http://local/print.css": incCss }], mount2);
			await new Promise((r) => setTimeout(r, 350));
			const incPages = Array.from(mount2.querySelectorAll(".pagedjs_page"));
			const incTarget = mount2.querySelector('[data-id="inc-target"]');
			const incExpectedPage = incTarget ? pageNumberOf(incTarget) : null;
			const incRef = mount2.querySelector(".ref");
			const incPseudo = incRef ? pseudoCounter(incRef) : null;
			// With `counter-increment: page 2` on body, each page adds 2; the
			// target's initial body presentation is on page 1.
			const incExpectedCounter = incExpectedPage != null ? incExpectedPage * 2 : null;
			check("increment-2 fixture paginated", incPages.length >= 2, incPages.length);
			check("increment-2 target initial page is 1", incExpectedPage === 1, incExpectedPage);
			check("target-counter honors page increment weight (2 per page)",
				incPseudo === incExpectedCounter,
				{ incPseudo, incExpectedCounter });

			const failedReferences = checks.filter((c) => !c.ok);
			if (failedReferences.length) {
				throw new Error("references in-page checks failed: " + JSON.stringify(failedReferences, null, 1));
			}

			return {
				pageCount: pages.length,
				theads: theads.length,
				initialHeadingPage,
				replicaHeadingPages,
				refs,
				increment: {
					pages: incPages.length,
					expectedPage: incExpectedPage,
					pseudo: incPseudo,
					expectedCounter: incExpectedCounter,
				},
				checkCount: checks.length,
			};
		},
		{ html: REFERENCES_HTML, css: REFERENCES_CSS, incHtml: INCREMENT_HTML, incCss: INCREMENT_CSS },
	);

		assert.ok(report.pageCount >= 4, `references: main document has several pages (got ${report.pageCount})`);
		assert.ok(report.theadCount >= 2, "references: header replicas exist to distinguish");
		assert.ok(report.replicaHeadingPages.length >= 1, "references: at least one replica page");
		assert.ok(report.replicaHeadingPages.every((pg) => pg > report.initialHeadingPage),
			"references: replicas are later than initial header");

		const byHref = Object.fromEntries(report.refs.map((r) => [r.href, r]));
		for (const href of ["#end-target", "#heading", "#mid-cell"]) {
			const r = byHref[href];
			assert.ok(r, `references: ref ${href} present`);
			assert.ok(r.marked, `references: ${href} marked by target-counter`);
			assert.equal(r.rulePage, r.expectedPage, `references: ${href} rule page follows source rules`);
			assert.equal(r.pseudoPage, r.expectedPage, `references: ${href} rendered counter matches page`);
		}
		assert.equal(byHref["#heading"].rulePage, report.initialHeadingPage,
			"references: heading counter uses the initial header page");
		assert.ok(!report.replicaHeadingPages.includes(byHref["#heading"].rulePage),
			"references: heading counter does not land on a replica page");

		assert.ok(report.increment.pages >= 2, "references: increment fixture paginated");
		assert.equal(report.increment.expectedPage, 1, "references: increment target starts on page 1");
		assert.equal(report.increment.pseudo, report.increment.expectedCounter,
			"references: counter arithmetic keeps reset/increment behavior");
		assert.ok(report.checkCount >= 12, `references: ran ${report.checkCount} in-page checks`);
	} finally {
		await page.close();
	}
}
