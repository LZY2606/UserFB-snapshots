/**
 * Shared contract suite for the linkify-element cross-inline-node mode.
 *
 * The suite is DOM-implementation agnostic: `env.createDoc(html)` builds a
 * fresh document for each case and `env.api` provides the linkify-element
 * module. It runs:
 *   - under `node --import ./task_support/loader.mjs task_support/run-contracts.mjs`
 *     with linkedom as the real DOM (task_support/contracts.mjs);
 *   - in real Chromium via task_support/browser.mjs and
 *     task_support/browser-contracts/contracts.html.
 *
 * Only the tiny assert surface below is used so the same file works with
 * node:assert/strict (counted by run-contracts.mjs) and the page's counter.
 */

/**
 * Dispatch a click event in a way that works for both linkedom and browsers.
 */
function click(el, doc) {
	const EventCtor = (doc && doc.defaultView && doc.defaultView.Event) || (typeof globalThis !== 'undefined' ? globalThis.Event : null);
	if (EventCtor && el.dispatchEvent) {
		el.dispatchEvent(new EventCtor('click', { bubbles: true, cancelable: true }));
	} else if (el.dispatchEvent) {
		el.dispatchEvent({ type: 'click', bubbles: true, cancelable: true });
	}
}

/** Walk parent nodes looking for an element with the given uppercase tag. */
function ancestorTag(el, tag) {
	let node = el;
	while (node) {
		if (node.nodeType === 1 && String(node.tagName || '').toUpperCase() === tag) {
			return node;
		}
		node = node.parentNode;
	}
	return null;
}

function throws(fn) {
	try {
		fn();
		return false;
	} catch (_) {
		return true;
	}
}

export async function runContractSuite(env) {
	const { assert: a, check, createDoc, api } = env;
	const { linkifyElement, linkifyElementCross } = api;

	/* ------------------------------------------------------------------ */
	/* 0. Public API surface                                               */
	/* ------------------------------------------------------------------ */

	a.ok(typeof linkifyElement === 'function', 'default export must be a function');
	a.ok(typeof linkifyElementCross === 'function', 'linkifyElementCross named export must exist');
	a.strictEqual(linkifyElement.cross, linkifyElementCross, 'linkifyElement.cross aliases the cross mode');
	a.ok(typeof linkifyElement.getDefaultRender === 'function', 'getDefaultRender must remain exposed');
	a.ok(typeof linkifyElement.helper === 'function', 'per-node helper must remain exposed');
	a.ok(typeof check === 'function', 'runner must provide check()');
	check(true, 'check() is wired through the counting runner');

	/* ------------------------------------------------------------------ */
	/* 1. Original per-text-node mode is preserved                         */
	/* ------------------------------------------------------------------ */

	{
		const doc = createDoc('<p id="d">See https://example.org/a now</p>');
		const p = doc.getElementById('d');
		const before = p.textContent;
		const ret = linkifyElement(p, null, doc);
		a.strictEqual(ret, p, 'default mode returns the original element');
		const anchor = p.querySelector('a');
		a.ok(anchor, 'per-node mode links a plain URL in one text node');
		a.strictEqual(anchor.getAttribute('href'), 'https://example.org/a', 'per-node href');
		a.strictEqual(anchor.textContent, 'https://example.org/a', 'per-node anchor text');
		a.strictEqual(p.textContent, before, 'per-node mode preserves visible text');
	}

	{
		const doc = createDoc('<p id="e">mail a@example.org to us</p>');
		const p = doc.getElementById('e');
		linkifyElement(p, null, doc);
		const anchor = p.querySelector('a');
		a.ok(anchor, 'per-node mode links email');
		a.strictEqual(anchor.getAttribute('href'), 'mailto:a@example.org', 'email href gets mailto:');
	}

	{
		const doc = createDoc('<p id="m">Visit https://a.org and https://b.org now</p>');
		const p = doc.getElementById('m');
		linkifyElement(p, null, doc);
		const anchors = p.querySelectorAll('a');
		a.strictEqual(anchors.length, 2, 'per-node mode links multiple tokens in one text node');
		a.strictEqual(anchors[0].getAttribute('href'), 'https://a.org', 'first per-node href');
		a.strictEqual(anchors[1].getAttribute('href'), 'https://b.org', 'second per-node href');
	}

	{
		const doc = createDoc('<p id="o">https://example.org</p>');
		const p = doc.getElementById('o');
		let clicks = 0;
		linkifyElement(
			p,
			{
				className: 'lf-link',
				target: '_blank',
				rel: 'noopener',
				events: { click: () => { clicks += 1; } },
			},
			doc,
		);
		const anchor = p.querySelector('a');
		a.strictEqual(anchor.getAttribute('class'), 'lf-link', 'per-node className option');
		a.strictEqual(anchor.getAttribute('target'), '_blank', 'per-node target option');
		a.strictEqual(anchor.getAttribute('rel'), 'noopener', 'per-node rel option');
		click(anchor, doc);
		a.strictEqual(clicks, 1, 'per-node events option attaches listeners');
	}

	{
		const doc = createDoc(
			'<div id="ig"><script id="s">var u = "https://script.example";</script>' +
				'<span id="sp">https://span.example</span></div>',
		);
		const root = doc.getElementById('ig');
		const script = doc.getElementById('s');
		linkifyElement(root, { ignoreTags: ['script'] }, doc);
		a.strictEqual(script.querySelectorAll('a').length, 0, 'ignoreTags leaves script untouched');
		a.ok(script.textContent.includes('https://script.example'), 'script text preserved');
		const span = doc.getElementById('sp');
		const anchor = span.querySelector('a');
		a.ok(anchor, 'non-ignored sibling still linkified');
		a.strictEqual(anchor.getAttribute('href'), 'https://span.example', 'ignored tag does not affect siblings');
	}

	{
		const doc = createDoc(
			'<p id="ic"><span class="dont">https://dont.example</span>' +
				'<span class="ok">https://ok.example</span></p>',
		);
		const p = doc.getElementById('ic');
		linkifyElement(p, { ignoreClasses: ['dont'] }, doc);
		const spans = p.querySelectorAll('span');
		a.strictEqual(spans[0].querySelectorAll('a').length, 0, 'ignoreClasses skips matching element');
		a.ok(spans[1].querySelector('a'), 'ignoreClasses does not affect other classes');
	}

	// The old mode keeps its per-text-node semantics: the URL split by
	// <strong> is NOT stitched (the leading fragment is recognized on its own).
	{
		const doc = createDoc('<p id="split">https://exa<strong>st</strong>.org</p>');
		const p = doc.getElementById('split');
		const strong = p.querySelector('strong');
		linkifyElement(p, null, doc);
		const anchors = p.querySelectorAll('a');
		a.strictEqual(anchors.length, 1, 'per-node mode creates one fragment link for the first text node');
		a.strictEqual(anchors[0].textContent, 'https://exa', 'per-node mode only sees the single text node');
		a.strictEqual(strong.parentNode, p, 'per-node mode leaves the strong as a sibling');
		a.strictEqual(ancestorTag(strong, 'A'), null, 'per-node mode does not wrap across strong');
	}

	a.ok(throws(() => linkifyElement(null, null, createDoc('<p></p>'))), 'default mode rejects non-element');
	a.ok(throws(() => linkifyElementCross({}, null, createDoc('<p></p>'))), 'cross mode rejects non-element');

	/* ------------------------------------------------------------------ */
	/* 2. Cross mode: canonical example, object identity and listeners      */
	/* ------------------------------------------------------------------ */

	let canonical;
	{
		const doc = createDoc('<div id="host"></div>');
		const host = doc.getElementById('host');

		const t1 = doc.createTextNode('https://exa');
		const strong = doc.createElement('strong');
		strong.id = 'site-strong';
		strong.setAttribute('data-marker', 'strong-1');
		const t2 = doc.createTextNode('mple');
		strong.appendChild(t2);
		const t3 = doc.createTextNode('.org/path');
		host.appendChild(t1);
		host.appendChild(strong);
		host.appendChild(t3);

		let strongClicks = 0;
		strong.addEventListener('click', () => { strongClicks += 1; });

		const handle = linkifyElementCross(host, null, doc);
		canonical = { doc, host, t1, t2, t3, strong, handle, getStrongClicks: () => strongClicks };

		a.ok(handle && typeof handle.undo === 'function', 'cross mode returns an undo handle');
		a.strictEqual(handle.element, host, 'handle.element is the processed root');
		a.strictEqual(handle.links.length, 1, 'canonical split URL yields exactly one link');
		const descriptor = handle.links[0];
		a.strictEqual(descriptor.type, 'url', 'stitched token type is url');
		a.strictEqual(descriptor.href, 'https://example.org/path', 'href comes from the concatenated token');
		a.strictEqual(descriptor.text, 'https://example.org/path', 'descriptor text is the concatenated token');

		const anchor = descriptor.anchor;
		a.strictEqual(anchor.nodeType, 1, 'created link is an element');
		a.strictEqual(String(anchor.tagName).toUpperCase(), 'A', 'created link is an anchor');
		a.strictEqual(anchor.getAttribute('href'), 'https://example.org/path', 'anchor href attribute');
		a.strictEqual(anchor.textContent, 'https://example.org/path', 'anchor text maps back to all source nodes');
		a.strictEqual(host.querySelectorAll('a').length, 1, 'exactly one anchor in the root');
		a.strictEqual(anchor.parentNode, host, 'anchor sits at the mapped range position');

		// Original inline element object is preserved, moved (not cloned).
		a.strictEqual(host.querySelector('strong'), strong, 'strong element object identity preserved');
		a.strictEqual(strong.parentNode, anchor, 'strong is moved inside the new anchor');
		a.strictEqual(t2.parentNode, strong, 'strong still contains its original text node');
		a.strictEqual(anchor.childNodes.length, 3, 'anchor wraps the three mapped source pieces');
		a.strictEqual(anchor.childNodes[0], t1, 'first original text node is wrapped in order');
		a.strictEqual(anchor.childNodes[1], strong, 'the strong element is wrapped as the same object');
		a.strictEqual(anchor.childNodes[2], t3, 'last original text node is wrapped in order');
		a.strictEqual(strong.getAttribute('data-marker'), 'strong-1', 'strong attributes are untouched');

		// The pre-existing listener on the strong still works after the move.
		click(strong, doc);
		a.strictEqual(strongClicks, 1, 'strong event listener survives wrapping');

		a.strictEqual(host.textContent, 'https://example.org/path', 'visible text is unchanged by stitching');
	}

	/* ------------------------------------------------------------------ */
	/* 3. Partial ranges: surrounding plain text is never wrapped          */
	/* ------------------------------------------------------------------ */

	{
		const doc = createDoc('<p id="partial">Before https://exa<strong>mple</strong>.org/path after</p>');
		const p = doc.getElementById('partial');
		const strong = p.querySelector('strong');
		const originalText = p.textContent;

		const handle = linkifyElementCross(p, null, doc);
		a.strictEqual(handle.links.length, 1, 'partial fixture yields one link');
		a.strictEqual(handle.links[0].href, 'https://example.org/path', 'partial fixture href');

		const anchor = p.querySelector('a');
		a.ok(anchor, 'partial fixture creates anchor');
		a.strictEqual(anchor.textContent, 'https://example.org/path', 'anchor covers only the URL range');
		a.strictEqual(p.textContent, originalText, 'no text lost or duplicated');
		a.strictEqual(anchor.parentNode, p, 'partial anchor parent is the paragraph');

		a.ok(anchor.previousSibling, 'there is a preceding text node');
		a.strictEqual(anchor.previousSibling.nodeType, 3, 'preceding sibling is text');
		a.strictEqual(anchor.previousSibling.nodeValue, 'Before ', 'leading plain text stays outside the link');
		a.ok(anchor.nextSibling, 'there is a following text node');
		a.strictEqual(anchor.nextSibling.nodeType, 3, 'following sibling is text');
		a.strictEqual(anchor.nextSibling.nodeValue, ' after', 'trailing plain text stays outside the link');

		a.strictEqual(p.querySelector('strong'), strong, 'partial case strong identity');
		a.strictEqual(strong.parentNode, anchor, 'partial case strong stays inside anchor');

		// Undo restores the exact original structure.
		handle.undo();
		a.strictEqual(handle.undone, true, 'handle reports undone');
		a.strictEqual(p.querySelectorAll('a').length, 0, 'undo removes the created anchor');
		a.strictEqual(p.querySelector('strong'), strong, 'undo restores the same strong object');
		a.strictEqual(p.childNodes.length, 3, 'undo collapses split text nodes (p has text/strong/text)');
		a.strictEqual(p.textContent, originalText, 'undo restores original text');
		handle.undo(); // idempotent
		a.strictEqual(p.querySelectorAll('a').length, 0, 'double undo is safe');
	}

	/* ------------------------------------------------------------------ */
	/* 4. Several stitched links in one rich paragraph                     */
	/* ------------------------------------------------------------------ */

	{
		const doc = createDoc(
			'<p id="multi">See https://exa<strong id="s1">mple</strong>.org and ' +
				'https://exa<em id="e1">mple</em>.com now</p>',
		);
		const p = doc.getElementById('multi');
		const strong = doc.getElementById('s1');
		const em = doc.getElementById('e1');
		const originalText = p.textContent;

		const handle = linkifyElementCross(p, null, doc);
		a.strictEqual(handle.links.length, 2, 'two cross-node links recognized');
		a.strictEqual(handle.links[0].href, 'https://example.org', 'first stitched href');
		a.strictEqual(handle.links[1].href, 'https://example.com', 'second stitched href');

		const anchors = p.querySelectorAll('a');
		a.strictEqual(anchors.length, 2, 'two anchors in the paragraph');
		a.strictEqual(anchors[0].textContent, 'https://example.org', 'first anchor exact range');
		a.strictEqual(anchors[1].textContent, 'https://example.com', 'second anchor exact range');
		a.strictEqual(anchors[0].querySelector('strong'), strong, 'first link keeps the same strong');
		a.strictEqual(anchors[1].querySelector('em'), em, 'second link keeps the same em');
		a.strictEqual(p.textContent, originalText, 'multi-link visible text preserved');

		// The plain gap between the links remains a text sibling.
		a.strictEqual(anchors[0].nextSibling.nodeValue, ' and ', 'gap text between links preserved');

		handle.undo();
		a.strictEqual(p.querySelectorAll('a').length, 0, 'multi undo removes both anchors');
		a.strictEqual(p.querySelector('strong'), strong, 'multi undo strong identity');
		a.strictEqual(p.querySelector('em'), em, 'multi undo em identity');
		a.strictEqual(p.textContent, originalText, 'multi undo restores text');
	}

	/* ------------------------------------------------------------------ */
	/* 5. Stitching boundaries                                             */
	/* ------------------------------------------------------------------ */

	// 5a. Block boundaries.
	{
		const doc = createDoc(
			'<div id="blk"><p id="p1">https://exa<strong>mple</strong>.org</p>' +
				'<p id="p2">https://example.com</p></div>',
		);
		const root = doc.getElementById('blk');
		const p1 = doc.getElementById('p1');
		const p2 = doc.getElementById('p2');
		const handle = linkifyElementCross(root, null, doc);
		a.strictEqual(handle.links.length, 2, 'one link per block');
		a.strictEqual(handle.links[0].href, 'https://example.org', 'block 1 stitched href');
		a.strictEqual(handle.links[1].href, 'https://example.com', 'block 2 href');
		const a1 = p1.querySelector('a');
		const a2 = p2.querySelector('a');
		a.ok(a1 && a2, 'anchors exist in each paragraph');
		a.strictEqual(a1.parentNode, p1, 'first anchor stays inside its block');
		a.strictEqual(a2.parentNode, p2, 'second anchor stays inside its block');
		a.strictEqual(ancestorTag(a1, 'P'), p1, 'no link crosses a block boundary');
		a.strictEqual(ancestorTag(a2, 'P'), p2, 'no link crosses a block boundary');
		handle.undo();
		a.strictEqual(root.querySelectorAll('a').length, 0, 'block case undo clean');
	}

	// 5b. <br> breaks the run and is preserved.
	{
		const doc = createDoc('<p id="bp">https://example.org<br id="br">https://example.net</p>');
		const p = doc.getElementById('bp');
		const br = doc.getElementById('br');
		const handle = linkifyElementCross(p, null, doc);
		a.strictEqual(handle.links.length, 2, 'br separates two runs');
		a.strictEqual(handle.links[0].href, 'https://example.org', 'before-br link');
		a.strictEqual(handle.links[1].href, 'https://example.net', 'after-br link');
		a.strictEqual(br.parentNode, p, 'br stays in its parent');
		a.strictEqual(p.childNodes[1], br, 'br keeps its order between the links');
		a.strictEqual(ancestorTag(br, 'A'), null, 'br is never wrapped by a link');
		a.ok(!handle.links.some((l) => l.anchor.contains && l.anchor.contains(br)), 'no anchor contains br');
		handle.undo();
		a.strictEqual(p.querySelector('#br'), br, 'br object identity after undo');
	}

	// 5c. Existing anchors are barriers, listeners/identity preserved, no nesting.
	{
		const doc = createDoc(
			'<p id="ap">https://example.org <a id="old" href="https://old.example">Old Link</a> ' +
				'https://example.com</p>',
		);
		const p = doc.getElementById('ap');
		const old = doc.getElementById('old');
		let oldClicks = 0;
		old.addEventListener('click', () => { oldClicks += 1; });

		const handle = linkifyElementCross(p, null, doc);
		a.strictEqual(handle.links.length, 2, 'only the two plain-text runs become new links');
		a.strictEqual(p.querySelectorAll('a').length, 3, 'existing + new anchors');
		a.strictEqual(old.getAttribute('href'), 'https://old.example', 'existing href untouched');
		a.strictEqual(old.textContent, 'Old Link', 'existing text untouched');
		a.strictEqual(old.querySelectorAll('a').length, 0, 'no nested anchor inside existing a');
		click(old, doc);
		a.strictEqual(oldClicks, 1, 'existing anchor listener preserved');

		// Re-running the mode must not nest or duplicate.
		const second = linkifyElementCross(p, null, doc);
		a.strictEqual(second.links.length, 0, 're-run creates no new links (anchors are barriers)');
		a.strictEqual(p.querySelectorAll('a').length, 3, 'anchor count stable on re-run');
		second.undo();

		handle.undo();
		a.strictEqual(p.querySelectorAll('a').length, 1, 'undo leaves only the pre-existing anchor');
		a.strictEqual(p.querySelector('a'), old, 'the surviving anchor is the original object');
	}

	// 5d. <code> is a stitching barrier and its subtree is untouched.
	{
		const doc = createDoc('<p id="cp">https://exa<code id="code">mple</code>.org/path</p>');
		const p = doc.getElementById('cp');
		const code = doc.getElementById('code');
		const codeText = code.firstChild;

		const handle = linkifyElementCross(p, null, doc);
		a.strictEqual(code.textContent, 'mple', 'code text preserved');
		a.strictEqual(code.firstChild, codeText, 'code text node object preserved');
		a.strictEqual(code.parentNode, p, 'code stays in place');
		a.strictEqual(code.querySelectorAll('a').length, 0, 'code subtree is not linkified by cross mode');
		a.strictEqual(ancestorTag(code, 'A'), null, 'code is not wrapped across the boundary');
		a.ok(
			!handle.links.some((l) => l.href === 'https://example.org/path'),
			'URLs are never concatenated across code',
		);
		a.strictEqual(handle.links.length, 1, 'only the run before the barrier is tokenized');
		a.strictEqual(handle.links[0].href, 'https://exa', 'pre-barrier run tokenized independently');

		handle.undo();
		a.strictEqual(p.querySelector('#code'), code, 'code identity after undo');
		a.strictEqual(code.firstChild, codeText, 'code text node identity after undo');
	}

	// 5e. <script> is a barrier and its source text is never rewritten.
	{
		const doc = createDoc(
			'<div id="sp-root"><script id="sc">var u = "https://script.example";</script>' +
				'<p id="sp-p">https://example.com</p></div>',
		);
		const root = doc.getElementById('sp-root');
		const script = doc.getElementById('sc');
		const handle = linkifyElementCross(root, null, doc);
		a.ok(script.textContent.includes('https://script.example'), 'script source preserved');
		a.strictEqual(script.querySelectorAll('a').length, 0, 'script contents not linkified');
		a.strictEqual(root.querySelectorAll('a').length, 1, 'visible paragraph still linkified');
		a.strictEqual(root.querySelector('a').getAttribute('href'), 'https://example.com', 'script barrier does not block siblings');
		handle.undo();
		a.strictEqual(root.querySelector('#sc'), script, 'script identity after undo');
	}

	// 5f. contenteditable="false" is a barrier.
	{
		const doc = createDoc('<p id="cep">https://exa<span id="ce" contenteditable="false">mple</span>.org</p>');
		const p = doc.getElementById('cep');
		const ce = doc.getElementById('ce');
		const handle = linkifyElementCross(p, null, doc);
		a.strictEqual(ce.getAttribute('contenteditable'), 'false', 'contenteditable attribute preserved');
		a.strictEqual(ce.textContent, 'mple', 'ce=false content preserved');
		a.strictEqual(ce.querySelectorAll('a').length, 0, 'ce=false subtree untouched');
		a.strictEqual(ancestorTag(ce, 'A'), null, 'no stitching across contenteditable=false');
		handle.undo();
		a.strictEqual(p.querySelector('#ce'), ce, 'ce=false identity after undo');
	}

	// 5g. Configured ignoreTags act as barriers.
	{
		const doc = createDoc('<p id="igp">https://exa<strong id="igstrong">mple</strong>.org</p>');
		const p = doc.getElementById('igp');
		const strong = doc.getElementById('igstrong');
		const handle = linkifyElementCross(p, { ignoreTags: ['strong'] }, doc);
		a.strictEqual(strong.parentNode, p, 'ignored tag is not moved into a link');
		a.strictEqual(ancestorTag(strong, 'A'), null, 'ignored tag is not wrapped');
		a.strictEqual(strong.textContent, 'mple', 'ignored tag content preserved');
		handle.undo();
		a.strictEqual(p.querySelector('#igstrong'), strong, 'ignored tag identity after undo');
	}

	// 5h. Configured ignoreClasses act as barriers.
	{
		const doc = createDoc(
			'<p id="icp">https://exa<span id="ign" class="do-not-link">mple</span>.org</p>',
		);
		const p = doc.getElementById('icp');
		const ignored = doc.getElementById('ign');
		const handle = linkifyElementCross(p, { ignoreClasses: ['do-not-link'] }, doc);
		a.strictEqual(ignored.parentNode, p, 'ignored class element stays in place');
		a.strictEqual(ancestorTag(ignored, 'A'), null, 'ignored class element not wrapped');
		handle.undo();
		a.strictEqual(p.querySelector('#ign'), ignored, 'ignored class element identity after undo');
	}

	/* ------------------------------------------------------------------ */
	/* 6. Undo is surgical: external additions survive                    */
	/* ------------------------------------------------------------------ */

	{
		const { doc, host, t1, strong, t3, handle, getStrongClicks } = canonical;

		// External code adds a node and an attribute while the handle is live.
		const extra = doc.createElement('span');
		extra.id = 'external';
		extra.textContent = 'added by external code';
		host.appendChild(extra);
		strong.setAttribute('data-external', 'added-later');

		const anchor = handle.links[0].anchor;
		a.ok(anchor.parentNode, 'anchor is connected before undo');

		handle.undo();

		a.strictEqual(handle.undone, true, 'canonical handle undone');
		a.strictEqual(anchor.parentNode, null, 'created anchor is removed from the tree');
		a.strictEqual(host.querySelectorAll('a').length, 0, 'all created links gone');

		// Original order and object identities restored, external node kept.
		a.strictEqual(host.childNodes.length, 4, 'original three pieces plus external node');
		a.strictEqual(host.childNodes[0], t1, 'first original text node object restored at index 0');
		a.strictEqual(host.childNodes[1], strong, 'strong object restored at index 1');
		a.strictEqual(host.childNodes[2], t3, 'last original text node object restored at index 2');
		a.strictEqual(host.childNodes[3], extra, 'externally added node is not removed');
		a.strictEqual(host.getElementById ? host.getElementById('external') : doc.getElementById('external'), extra, 'external node remains queryable');

		// Original text values restored after split/wrap.
		a.strictEqual(t1.nodeValue, 'https://exa', 'original first text value restored');
		a.strictEqual(t3.nodeValue, '.org/path', 'original last text value restored');
		a.strictEqual(strong.firstChild.nodeValue, 'mple', 'strong text value intact');

		// Attributes: ours pre-existing marker and the externally added one.
		a.strictEqual(strong.getAttribute('data-marker'), 'strong-1', 'pre-existing attribute survives undo');
		a.strictEqual(strong.getAttribute('data-external'), 'added-later', 'externally added attribute is not overwritten');

		// The strong's listener is still the same registered function.
		click(strong, doc);
		a.strictEqual(getStrongClicks(), 2, 'strong listener still fires after undo (was 1)');

		// Undo again is a no-op and does not touch the external node.
		handle.undo();
		a.strictEqual(host.childNodes.length, 4, 'double undo keeps external node');
		a.strictEqual(host.childNodes[3], extra, 'external node still present after double undo');

		// A fresh run after undo works and a second concurrent run nests nothing.
		const again = linkifyElementCross(host, null, doc);
		a.strictEqual(again.links.length, 1, 'cross mode works again after undo');
		a.strictEqual(host.querySelectorAll('a').length, 1, 'one link after re-run');
		const concurrent = linkifyElementCross(host, null, doc);
		a.strictEqual(concurrent.links.length, 0, 'concurrent re-run creates no nested links');
		a.strictEqual(host.querySelectorAll('a').length, 1, 'still exactly one anchor');
		concurrent.undo();
		again.undo();
		a.strictEqual(host.querySelectorAll('a').length, 0, 'clean after undoing both handles');
		a.strictEqual(host.childNodes[1], strong, 'strong identity survives the full run/undo cycle');
	}

	/* ------------------------------------------------------------------ */
	/* 7. Options and edge inputs in cross mode                           */
	/* ------------------------------------------------------------------ */

	{
		const doc = createDoc('<p id="opt">See https://exa<strong>mple</strong>.org now</p>');
		const p = doc.getElementById('opt');
		let anchorClicks = 0;
		const handle = linkifyElementCross(
			p,
			{
				className: 'cross-link',
				target: '_blank',
				rel: 'noreferrer',
				events: { click: () => { anchorClicks += 1; } },
			},
			doc,
		);
		const anchor = handle.links[0].anchor;
		a.strictEqual(anchor.getAttribute('class'), 'cross-link', 'cross className');
		a.strictEqual(anchor.getAttribute('target'), '_blank', 'cross target');
		a.strictEqual(anchor.getAttribute('rel'), 'noreferrer', 'cross rel');
		click(anchor, doc);
		a.strictEqual(anchorClicks, 1, 'cross events option listener fires on the anchor');
		handle.undo();
	}

	{
		const doc = createDoc('<p id="val">one https://ok.org two https://blocked.org</p>');
		const p = doc.getElementById('val');
		const handle = linkifyElementCross(p, { validate: (value) => !String(value).includes('blocked') }, doc);
		a.strictEqual(handle.links.length, 1, 'validate filters tokens');
		a.strictEqual(handle.links[0].href, 'https://ok.org', 'validated link kept');
		a.ok(p.textContent.includes('https://blocked.org'), 'rejected token text remains');
		handle.undo();
	}

	{
		const doc = createDoc('<p id="mail">write to a@<strong>b</strong>.com today</p>');
		const p = doc.getElementById('mail');
		const strong = p.querySelector('strong');
		const handle = linkifyElementCross(p, null, doc);
		a.strictEqual(handle.links.length, 1, 'cross mode stitches email across strong');
		a.strictEqual(handle.links[0].type, 'email', 'stitched token type email');
		a.strictEqual(handle.links[0].href, 'mailto:a@b.com', 'stitched email href');
		a.strictEqual(handle.links[0].anchor.textContent, 'a@b.com', 'email anchor range text');
		a.strictEqual(strong.parentNode, handle.links[0].anchor, 'email link preserves strong');
		handle.undo();
		a.strictEqual(p.querySelector('strong'), strong, 'email undo identity');
	}

	{
		const doc = createDoc('<p id="plain">Just some ordinary text with no links at all.</p>');
		const p = doc.getElementById('plain');
		const textNode = p.firstChild;
		const handle = linkifyElementCross(p, null, doc);
		a.strictEqual(handle.links.length, 0, 'no-link input yields no descriptors');
		a.strictEqual(p.firstChild, textNode, 'no-link run does not replace text nodes');
		a.strictEqual(p.querySelectorAll('a').length, 0, 'no anchors created');
		handle.undo();
		a.strictEqual(p.firstChild, textNode, 'undo on empty handle is harmless');
	}

	{
		// Mode switch through the default export option.
		const doc = createDoc('<p id="mode">https://exa<strong>mple</strong>.org</p>');
		const p = doc.getElementById('mode');
		const handle = linkifyElement(p, { mode: 'cross-inline' }, doc);
		a.ok(handle && typeof handle.undo === 'function', 'default export dispatches mode: cross-inline');
		a.strictEqual(handle.links.length, 1, 'dispatched cross mode finds the stitched link');
		a.strictEqual(p.querySelector('a').getAttribute('href'), 'https://example.org', 'dispatched mode href');
		handle.undo();
	}

	{
		// A container with several independent roots in one call: one handle
		// covers all links and one undo restores everything.
		const doc = createDoc(
			'<div id="many"><p>https://exa<strong>1</strong>.org</p>' +
				'<p>https://exa<strong>2</strong>.org</p></div>',
		);
		const root = doc.getElementById('many');
		const strongs = root.querySelectorAll('strong');
		const handle = linkifyElementCross(root, null, doc);
		a.strictEqual(handle.links.length, 2, 'one call processes all runs under the root');
		a.strictEqual(root.querySelectorAll('a').length, 2, 'two anchors total');
		handle.undo();
		a.strictEqual(root.querySelectorAll('a').length, 0, 'single undo removes both links');
		a.strictEqual(root.querySelectorAll('strong').length, 2, 'both strong elements restored');
		a.strictEqual(root.querySelectorAll('strong')[0], strongs[0], 'first strong identity');
		a.strictEqual(root.querySelectorAll('strong')[1], strongs[1], 'second strong identity');
	}
}
