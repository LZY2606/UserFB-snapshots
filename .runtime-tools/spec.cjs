/* Acceptance spec for the retryable/per-query virtual_scroll work.
 * Runs against the real src bundle in jsdom via .runtime-tools/harness.cjs. */
const H = require('./harness.cjs');
const {
	assert, installDom, loadTomSelect, wait, setup, typeQuery, clearQuery,
	scrollDropdown, clickRetry, optionValues, test, run,
} = H;

installDom();
const TomSelect = loadTomSelect();

/* One-shot shouldLoadMore gate: arm with requestMore(); the predicate consumes
 * the arm so the end-of-callback automatic check cannot cascade pages. */
function withGate(options = {}) {
	const gate = { armed: false };
	options.shouldLoadMore = function () {
		if (gate.armed) { gate.armed = false; return true; }
		return false;
	};
	return {
		options,
		requestMore(instance) {
			gate.armed = true;
			scrollDropdown(instance);
		},
	};
}

/* Local controllable paginated source. Cursors are { q, page }. Every request is
 * held until the test resolves/fails it, so callbacks can be ordered arbitrarily. */
function createServer(pages) {
	const requests = [];
	const pending = new Map();
	let idc = 0;
	return {
		requests,
		pending,
		firstUrl(q) { return { q, page: 0 }; },
		load(query, callback) {
			const cursor = this.getUrl(query);
			const id = ++idc;
			const req = { id, query, page: cursor.page, cursor, cb: callback, ts: this };
			pending.set(id, req);
			requests.push(req);
			return req;
		},
		find(query, page) {
			return [...pending.values()].find((r) => r.query === query && (page === undefined || r.page === page));
		},
		async resolve(req, data) {
			if (!req) throw new Error('resolve(): missing request');
			const table = pages[req.query] || [];
			const payload = data !== undefined ? data : (table[req.page] || []);
			const next = req.page + 1 < table.length ? { q: req.query, page: req.page + 1 } : null;
			req.ts.setNextUrl(req.query, next);
			req.cb(payload);
			pending.delete(req.id);
			return req;
		},
		fail(req, mode = 'bare') {
			if (!req) throw new Error('fail(): missing request');
			if (mode === 'error') {
				req.cb(undefined, undefined, new Error('simulated network failure'));
			} else {
				// docs convention: fetch().catch(() => callback())
				req.cb();
			}
			pending.delete(req.id);
		},
	};
}

const opts = (server, extra = {}) => Object.assign({
	maxOptions: null,
	firstUrl: (q) => server.firstUrl(q),
	load(q, cb) { return server.load.call(this, q, cb); },
}, extra);

const orderOf = (instance) =>
	Array.from(instance.dropdown_content.querySelectorAll('[role="option"]')).map((el) => el.dataset.value);

const footer = (instance, cls) => instance.dropdown_content.querySelectorAll('.' + cls).length;

async function mount(server, extra, html) {
	const gate = withGate(opts(server, extra));
	const mounted = setup(TomSelect, { html: html || '<input type="text">', options: gate.options });
	mounted.gate = gate;
	mounted.server = server;
	mounted.destroy = () => { try { mounted.instance.destroy(); } catch (e) {} mounted.container.remove(); };
	mounted.instance.open();
	await wait(10);
	return mounted;
}

/* ------------------------------------------------------------------ */
test('S1: failed second page keeps the cursor and retries the same page (button + method, both failure signals)', async () => {
	const server = createServer({
		a: [
			[{ value: 'a-p0-i0', text: 'a p0 0' }, { value: 'a-p0-i1', text: 'a p0 1' }, { value: 'a-p0-i2', text: 'a p0 2' }, { value: 'a-p0-i3', text: 'a p0 3' }],
			[{ value: 'a-p1-i0', text: 'a p1 0' }, { value: 'a-p1-i1', text: 'a p1 1' }, { value: 'a-p1-i2', text: 'a p1 2' }, { value: 'a-p1-i3', text: 'a p1 3' }],
		],
		b: [
			[{ value: 'b-p0-i0', text: 'b p0 0' }],
			[{ value: 'b-p1-i0', text: 'b p1 0' }],
		],
	});
	const m = await mount(server);
	const { instance } = m;

	typeQuery(instance, 'a');
	await wait(0);
	const reqA0 = server.find('a', 0);
	assert.ok(reqA0, 'a page0 request should be pending');
	await server.resolve(reqA0);
	await wait(0);
	assert.deepEqual(optionValues(instance), ['a-p0-i0', 'a-p0-i1', 'a-p0-i2', 'a-p0-i3']);
	assert.equal(footer(instance, 'loading-more-results'), 1, 'cursor for page1 should show loading_more');

	// Request page 2 (cursor {q:a,page:1}) and fail it with the bare-callback convention.
	m.gate.requestMore(instance);
	await wait(0);
	const reqA1 = server.find('a', 1);
	assert.ok(reqA1, 'a page1 request should be pending');
	assert.deepEqual(reqA1.cursor, { q: 'a', page: 1 });
	const callsBeforeRetry = server.requests.filter((r) => r.query === 'a' && r.page === 1).length;
	assert.equal(callsBeforeRetry, 1);

	server.fail(reqA1, 'bare');
	await wait(0);

	assert.equal(instance.loading, 0, 'loading counter must be balanced after failure');
	assert.ok(!instance.wrapper.classList.contains('loading'), 'loading class removed after failure');
	assert.equal(instance.dropdown_content.getAttribute('aria-busy'), null, 'listbox not busy after failure');
	assert.equal(footer(instance, 'load-error-results'), 1, 'retry footer rendered');
	assert.equal(footer(instance, 'retry-load-more'), 1, 'retry button rendered');
	assert.equal(footer(instance, 'loading-more-results'), 0, 'loading indicator replaced by error footer');

	// The committed cursor must still be the failed page's cursor.
	assert.deepEqual(instance.getUrl('a'), { q: 'a', page: 1 }, 'getUrl must return the same cursor for retry');

	// Click the retry button -> same cursor requested again.
	clickRetry(instance);
	await wait(0);
	const retryA1 = server.find('a', 1);
	assert.ok(retryA1, 'retry should issue a new page1 request');
	assert.deepEqual(retryA1.cursor, { q: 'a', page: 1 }, 'retry must use the SAME cursor');
	assert.equal(server.requests.filter((r) => r.query === 'a' && r.page === 1).length, 2, 'page1 requested twice (failed + retry)');

	await server.resolve(retryA1);
	await wait(0);
	assert.deepEqual(optionValues(instance), [
		'a-p0-i0', 'a-p0-i1', 'a-p0-i2', 'a-p0-i3',
		'a-p1-i0', 'a-p1-i1', 'a-p1-i2', 'a-p1-i3',
	], 'successful retry merges the page in order');
	assert.equal(footer(instance, 'load-error-results'), 0, 'error footer cleared after success');
	assert.equal(footer(instance, 'no-more-results'), 1, 'server signalled end after last page');

	// Second failure signal (error argument) + programmatic retryLoad().
	typeQuery(instance, 'b');
	await wait(0);
	await server.resolve(server.find('b', 0));
	await wait(0);
	m.gate.requestMore(instance);
	await wait(0);
	const reqB1 = server.find('b', 1);
	server.fail(reqB1, 'error');
	await wait(0);
	assert.equal(footer(instance, 'load-error-results'), 1);
	assert.equal(instance.retryLoad('b'), true, 'retryLoad returns true');
	await wait(0);
	const retryB1 = server.find('b', 1);
	assert.ok(retryB1, 'programmatic retry issues page1');
	assert.deepEqual(retryB1.cursor, { q: 'b', page: 1 });
	await server.resolve(retryB1);
	await wait(0);
	assert.deepEqual(optionValues(instance), ['b-p0-i0', 'b-p1-i0']);
	assert.equal(instance.retryLoad('b'), false, 'nothing to retry after success');

	m.destroy();
});

/* ------------------------------------------------------------------ */
test('S2: ab -> abc -> ab keeps each query pages/cursor and late callbacks cannot clobber', async () => {
	const server = createServer({
		ab: [
			[{ value: 'ab-p0-0', text: 'ab 0' }, { value: 'ab-p0-1', text: 'ab 1' }, { value: 'ab-p0-2', text: 'ab 2' }, { value: 'ab-p0-3', text: 'ab 3' }],
			[{ value: 'ab-p1-0', text: 'ab 4' }, { value: 'ab-p1-1', text: 'ab 5' }, { value: 'ab-p1-2', text: 'ab 6' }, { value: 'ab-p1-3', text: 'ab 7' }],
		],
		abc: [
			[{ value: 'abc-p0-0', text: 'abc 0' }, { value: 'abc-p0-1', text: 'abc 1' }, { value: 'abc-p0-2', text: 'abc 2' }, { value: 'abc-p0-3', text: 'abc 3' }],
			[{ value: 'abc-p1-0', text: 'abc 4' }, { value: 'abc-p1-1', text: 'abc 5' }],
		],
	});
	const m = await mount(server);
	const { instance } = m;

	typeQuery(instance, 'ab');
	await wait(0);
	await server.resolve(server.find('ab', 0));
	await wait(0);
	assert.deepEqual(orderOf(instance), ['ab-p0-0', 'ab-p0-1', 'ab-p0-2', 'ab-p0-3']);

	// Load ab page 2 and leave it pending while switching away.
	m.gate.requestMore(instance);
	await wait(0);
	const abP1 = server.find('ab', 1);
	assert.ok(abP1);

	// Switch to abc; its first page is also left pending.
	typeQuery(instance, 'abc');
	await wait(0);
	const abcP0 = server.find('abc', 0);
	assert.ok(abcP0);
	assert.equal(instance.loading, 2, 'both requests in flight');

	// abc answers first and becomes the visible menu.
	await server.resolve(abcP0);
	await wait(0);
	assert.deepEqual(orderOf(instance), ['abc-p0-0', 'abc-p0-1', 'abc-p0-2', 'abc-p0-3']);
	assert.equal(instance.dropdown_content.getAttribute('aria-busy'), 'true', 'ab page still pending keeps busy');

	// The late ab page-2 response lands while abc is active.
	await server.resolve(abP1);
	await wait(0);
	assert.equal(instance.loading, 0, 'late callback balances its own request');
	assert.equal(instance.dropdown_content.getAttribute('aria-busy'), null);
	assert.deepEqual(orderOf(instance), ['abc-p0-0', 'abc-p0-1', 'abc-p0-2', 'abc-p0-3'], 'late ab callback must not overwrite the abc menu');
	assert.deepEqual(optionValues(instance), ['abc-p0-0', 'abc-p0-1', 'abc-p0-2', 'abc-p0-3']);

	// Switch back to ab: its two confirmed pages are restored in order with NO new request.
	const reqCountBefore = server.requests.length;
	typeQuery(instance, 'ab');
	await wait(0);
	assert.equal(server.requests.length, reqCountBefore, 'returning to a cached query must not refetch');
	assert.deepEqual(orderOf(instance), [
		'ab-p0-0', 'ab-p0-1', 'ab-p0-2', 'ab-p0-3',
		'ab-p1-0', 'ab-p1-1', 'ab-p1-2', 'ab-p1-3',
	], 'ab cached pages restored in return order');
	assert.equal(footer(instance, 'no-more-results'), 1, 'ab cursor reached end (page2 set next=null)');

	// Switch to abc again: its cache (page0) and its own cursor (page1) are intact.
	typeQuery(instance, 'abc');
	await wait(0);
	assert.deepEqual(orderOf(instance), ['abc-p0-0', 'abc-p0-1', 'abc-p0-2', 'abc-p0-3'], 'abc cache restored');
	assert.equal(footer(instance, 'loading-more-results'), 1, 'abc saved cursor (page1) still available');
	m.gate.requestMore(instance);
	await wait(0);
	const abcP1 = server.find('abc', 1);
	assert.ok(abcP1, 'abc page1 requested from its independently saved cursor');
	assert.deepEqual(abcP1.cursor, { q: 'abc', page: 1 });
	await server.resolve(abcP1);
	await wait(0);
	assert.deepEqual(orderOf(instance), ['abc-p0-0', 'abc-p0-1', 'abc-p0-2', 'abc-p0-3', 'abc-p1-0', 'abc-p1-1']);

	m.destroy();
});

/* ------------------------------------------------------------------ */
test('S3: three queries in flight, callbacks resolved fully out of order stay isolated', async () => {
	const server = createServer({
		'ab': [[{ value: 'ab-x0', text: 'ab x0' }, { value: 'ab-x1', text: 'ab x1' }]],
		'abc': [[{ value: 'abc-x0', text: 'abc x0' }, { value: 'abc-x1', text: 'abc x1' }]],
		'abd': [[{ value: 'abd-x0', text: 'abd x0' }, { value: 'abd-x1', text: 'abd x1' }]],
	});
	const m = await mount(server);
	const { instance } = m;

	typeQuery(instance, 'ab');
	typeQuery(instance, 'abc');
	typeQuery(instance, 'abd');
	await wait(0);
	const rAb = server.find('ab', 0);
	const rAbc = server.find('abc', 0);
	const rAbd = server.find('abd', 0);
	assert.ok(rAb && rAbc && rAbd);
	assert.equal(instance.loading, 3);

	// Resolve in reverse order of the queries typed; the active query is abd.
	await server.resolve(rAbc);
	await wait(0);
	assert.deepEqual(orderOf(instance), [], 'stale abc response must not paint the active (pending abd) menu');

	await server.resolve(rAbd);
	await wait(0);
	assert.deepEqual(orderOf(instance), ['abd-x0', 'abd-x1'], 'active abd response paints');
	assert.equal(instance.loading, 1, 'ab still pending');

	await server.resolve(rAb);
	await wait(0);
	assert.equal(instance.loading, 0);
	assert.deepEqual(orderOf(instance), ['abd-x0', 'abd-x1'], 'late ab does not clobber abd');

	typeQuery(instance, 'ab');
	await wait(0);
	assert.deepEqual(orderOf(instance), ['ab-x0', 'ab-x1'], 'ab cache survives scrambled callbacks');

	typeQuery(instance, 'abc');
	await wait(0);
	assert.deepEqual(orderOf(instance), ['abc-x0', 'abc-x1'], 'abc cache survives scrambled callbacks');

	m.destroy();
});

/* ------------------------------------------------------------------ */
test('S4: duplicate value updates in place and keeps its first-occurrence position', async () => {
	const server = createServer({
		d: [
			[
				{ value: 'd-1', text: 'd one' },
				{ value: 'd-dup', text: 'd duplicate v1' },
				{ value: 'd-2', text: 'd two' },
			],
			[
				{ value: 'd-3', text: 'd three' },
				{ value: 'd-dup', text: 'd duplicate v2 UPDATED' },
				{ value: 'd-4', text: 'd four' },
			],
		],
		other: [[{ value: 'other-0', text: 'other' }]],
	});
	const m = await mount(server, { labelField: 'text', searchField: ['value', 'text'] });
	const { instance } = m;

	typeQuery(instance, 'd');
	await wait(0);
	await server.resolve(server.find('d', 0));
	await wait(0);
	assert.deepEqual(orderOf(instance), ['d-1', 'd-dup', 'd-2']);
	assert.equal(instance.options['d-dup'].text, 'd duplicate v1');

	m.gate.requestMore(instance);
	await wait(0);
	await server.resolve(server.find('d', 1));
	await wait(0);

	assert.equal(Object.keys(instance.options).length, 5, 'duplicate value merges into one option');
	assert.equal(instance.options['d-dup'].text, 'd duplicate v2 UPDATED', 'duplicate payload updates the option');
	assert.deepEqual(orderOf(instance), ['d-1', 'd-dup', 'd-2', 'd-3', 'd-4'], 'duplicate keeps first-occurrence position');
	const dupNode = instance.dropdown_content.querySelector('[role="option"][data-value="d-dup"]');
	assert.ok(dupNode, 'dup option node rendered');
	assert.ok(dupNode.textContent.includes('UPDATED'), 'rendered duplicate shows updated label');
	assert.equal(orderOf(instance).indexOf('d-dup'), 1, 'dup stays at its original index (1), not moved to page 2');

	// Switch away and back: cache replay must preserve the update and position.
	typeQuery(instance, 'other');
	await wait(0);
	await server.resolve(server.find('other', 0));
	await wait(0);
	assert.deepEqual(orderOf(instance), ['other-0']);

	typeQuery(instance, 'd');
	await wait(0);
	assert.equal(server.requests.filter((r) => r.query === 'd').length, 2, 'returning to d uses cache, no refetch');
	assert.equal(instance.options['d-dup'].text, 'd duplicate v2 UPDATED');
	assert.deepEqual(orderOf(instance), ['d-1', 'd-dup', 'd-2', 'd-3', 'd-4']);
	assert.ok(instance.dropdown_content.querySelector('[role="option"][data-value="d-dup"]').textContent.includes('UPDATED'));

	m.destroy();
});

/* ------------------------------------------------------------------ */
test('S5: maxOptions limits rendering only; pagination follows the server cursor', async () => {
	const pages = { m: [] };
	for (let p = 0; p < 3; p++) {
		pages.m[p] = [];
		for (let i = 0; i < 4; i++) pages.m[p].push({ value: `m-p${p}-i${i}`, text: `m ${p}-${i}` });
	}
	const server = createServer(pages);
	const m = await mount(server, { maxOptions: 2 });
	const { instance } = m;

	typeQuery(instance, 'm');
	await wait(0);
	await server.resolve(server.find('m', 0));
	await wait(0);
	assert.equal(orderOf(instance).length, 2, 'maxOptions caps rendered options');
	assert.equal(optionValues(instance).length, 4, 'all page options remain in the store');
	assert.equal(footer(instance, 'loading-more-results'), 1, 'display cap does not hide the next cursor');
	assert.equal(footer(instance, 'no-more-results'), 0);

	m.gate.requestMore(instance);
	await wait(0);
	await server.resolve(server.find('m', 1));
	await wait(0);
	assert.equal(orderOf(instance).length, 2, 'still only 2 rendered');
	assert.equal(optionValues(instance).length, 8);
	assert.equal(footer(instance, 'loading-more-results'), 1, 'cursor page2 still drives pagination');

	m.gate.requestMore(instance);
	await wait(0);
	await server.resolve(server.find('m', 2));
	await wait(0);
	assert.equal(optionValues(instance).length, 12, 'every page fetched despite the display cap');
	assert.deepEqual(server.requests.map((r) => r.page), [0, 1, 2], 'three pages requested in order');
	assert.equal(footer(instance, 'loading-more-results'), 0);
	assert.equal(footer(instance, 'no-more-results'), 1, 'end only when the cursor is null');

	m.destroy();
});

/* ------------------------------------------------------------------ */
test('S6: selected items stay in items/tags even when absent from the current page', async () => {
	const server = createServer({
		z: [
			[{ value: 'z-0', text: 'z zero' }, { value: 'z-1', text: 'z one' }, { value: 'z-2', text: 'z two' }],
		],
	});
	const html = `<select multiple><option value="keep" selected>Keep Selected</option></select>`;
	const m = await mount(server, { hideSelected: false, maxOptions: null, labelField: 'text', searchField: 'text' }, html);
	const { instance } = m;

	assert.deepEqual(instance.items, ['keep'], 'markup selected value is an item');
	const tagBefore = instance.control.querySelector('[data-ts-item]');
	assert.ok(tagBefore && tagBefore.dataset.value === 'keep', 'selected tag rendered before search');

	typeQuery(instance, 'z');
	await wait(0);
	await server.resolve(server.find('z', 0));
	await wait(0);

	assert.deepEqual(instance.items, ['keep'], 'selected item retained after remote page load');
	assert.ok(instance.options['keep'], 'selected option data retained in options store');
	const tagAfter = instance.control.querySelector('[data-ts-item]');
	assert.ok(tagAfter && tagAfter.dataset.value === 'keep', 'selected tag still rendered while z results show');
	assert.deepEqual(orderOf(instance), ['z-0', 'z-1', 'z-2'], 'current page renders only z results');
	assert.equal(instance.dropdown_content.querySelector('[data-value="keep"]'), null, 'keep is not part of the z page/menu');

	// Switch query and back; the selection survives.
	typeQuery(instance, 'zz');
	await wait(0);
	typeQuery(instance, 'z');
	await wait(0);
	assert.deepEqual(instance.items, ['keep']);
	const tagFinal = instance.control.querySelector('[data-ts-item]');
	assert.ok(tagFinal && tagFinal.dataset.value === 'keep');

	m.destroy();
});

/* ------------------------------------------------------------------ */
test('S7: destroying the component with pending requests and late callbacks does not throw', async () => {
	const server = createServer({
		ab: [[{ value: 'ab-0', text: 'ab' }], [{ value: 'ab-1', text: 'ab2' }]],
	});
	const m = await mount(server);
	const { instance } = m;

	typeQuery(instance, 'ab');
	await wait(0);
	const r0 = server.find('ab', 0);
	await server.resolve(r0);
	await wait(0);
	m.gate.requestMore(instance);
	await wait(0);
	const r1 = server.find('ab', 1);
	assert.ok(r0 && r1);

	// Destroy while both requests are in flight.
	assert.doesNotThrow(() => m.destroy());
	assert.ok(!document.body.contains(instance.wrapper), 'wrapper removed on destroy');

	// Late success/failure callbacks after destroy must be swallowed.
	assert.doesNotThrow(() => server.resolve(r0));
	assert.doesNotThrow(() => server.fail(r1, 'error'));
	await wait(20);
	assert.equal(server.pending.size, 0);
});

test('S8: a debounced loader firing after destroy is safe', async () => {
	const server = createServer({ q: [[{ value: 'q-0', text: 'q' }]] });
	const gate = withGate({
		maxOptions: null,
		loadThrottle: 30,
		firstUrl: (q) => server.firstUrl(q),
		load(q, cb) { return server.load.call(this, q, cb); },
	});
	const mounted = setup(TomSelect, { options: gate.options });
	mounted.instance.open();
	await wait(5);
	typeQuery(mounted.instance, 'q');
	// Destroy before the 30ms load debounce fires.
	assert.doesNotThrow(() => mounted.instance.destroy());
	mounted.container.remove();
	await wait(80);
	// The debounced user loader ran post-destroy and parked a request; resolve it.
	const req = server.find('q', 0);
	assert.ok(req, 'debounced loader still ran (contract preserved)');
	assert.doesNotThrow(() => server.resolve(req));
	await wait(20);
});

run();
